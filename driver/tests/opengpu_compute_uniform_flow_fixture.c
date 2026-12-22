/* Actual ioctl -> scheduler -> private VM -> MMIO -> POP -> job retirement.
 * Kernel primitives and hardware replies are simulated, not GPU execution. */
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "opengpu_drm.h"
#include "opengpu_compute_texture_bound_view.h"
#include "opengpu_compute_features.h"
#include "opengpu_compute_uniform_command.h"
#include "opengpu_compute_uniform_records.h"
#include "opengpu_compute_counter_source.h"
#include "opengpu_compute_indirect_source.h"
#include "opengpu_staging_validator.h"
#include "opengpu_backing_identity.h"
#include "opengpu_atomic_counter_command.h"
#include "opengpu_compute_texture_command.h"
#include "opengpu_storage_command.h"
#include "opengpu_image_view_descriptor.h"
#include "opengpu_shader_image_command.h"
#include "opengpu_storage_descriptor.h"
#include "opengpu_shader_validator.h"
#include "opengpu_compute_uniform_counter_source_program.h"
#include "opengpu_kernarg_va.h"
#include "opengpu_tessellation_completion.h"
#include "opengpu_tessellation_joint_host.h"
#include "opengpu_native_completion.h"
#include "opengpu_unified_completion.h"
#include <stddef.h>
_Static_assert(sizeof(struct drm_opengpu_compute_uniform_view)==16,"uniform UAPI view size");
_Static_assert(offsetof(struct drm_opengpu_compute_uniform_view,handle)==8,"uniform UAPI handle offset");
_Static_assert(offsetof(struct drm_opengpu_compute_uniform_view,bytes)==12,"uniform UAPI size offset");
_Static_assert(sizeof(struct drm_opengpu_compute_counter_source)==16,"counter source UAPI size");
_Static_assert(offsetof(struct drm_opengpu_compute_counter_source,handle)==8,"counter source handle offset");
_Static_assert(offsetof(struct drm_opengpu_compute_counter_source,count)==12,"counter source count offset");
_Static_assert(sizeof(struct drm_opengpu_compute_counter_source_resources)==sizeof(struct drm_opengpu_compute_uniform_resources)+32,"counter source wrapper UAPI size");
_Static_assert(sizeof(struct drm_opengpu_compute_indirect_source)==16,"indirect source UAPI size");
_Static_assert(offsetof(struct drm_opengpu_compute_indirect_resources,source)==sizeof(struct drm_opengpu_compute_counter_source_resources),"indirect source offset");
_Static_assert(sizeof(struct drm_opengpu_compute_indirect_resources)==sizeof(struct drm_opengpu_compute_counter_source_resources)+40,"indirect wrapper UAPI size");
_Static_assert(offsetof(struct drm_opengpu_compute_indirect_resources,v2)==offsetof(struct drm_opengpu_compute_indirect_resources,pad),"v2 preserves v1 padding offset");
_Static_assert(sizeof(struct drm_opengpu_compute_indirect_options)==8&&offsetof(struct drm_opengpu_compute_indirect_options,reserved)==4,"v2 preserves v1 padding size and reserved offset");
typedef uint64_t u64;
typedef uint64_t dma_addr_t;
typedef unsigned char u8;
#define U32_MAX UINT32_MAX
#define U16_MAX UINT16_MAX
#define OPENGPU_MMU_PAGE_SIZE 4096u
#define OPENGPU_MMU_POLICY_UNCACHED 2u
#define OPENGPU_MAX_TEMP_MAPPINGS 8u
#define OPENGPU_DRAW_WAIT_MS 30000u
#define GFP_KERNEL 0
#define DMA_RESV_USAGE_READ 1
#define DMA_RESV_USAGE_WRITE 2
#define DRM_EXEC_INTERRUPTIBLE_WAIT 1
#define DRM_EXEC_IGNORE_DUPLICATES 2
#define upper_32_bits(v) ((u64)(v) >> 32)
#define lower_32_bits(v) ((u32)(v))
#define check_add_overflow(a,b,p) __builtin_add_overflow(a,b,p)
#define check_mul_overflow(a,b,p) __builtin_mul_overflow(a,b,p)
#define min_t(t,a,b) ((t)(a)<(t)(b)?(t)(a):(t)(b))
#define ARRAY_SIZE(a) (sizeof(a)/sizeof((a)[0]))
#define u64_to_user_ptr(v) ((void *)(uintptr_t)(v))
#define READ_ONCE(v) (v)
#define WRITE_ONCE(v,x) ((v)=(x))
#define ERR_PTR(e) ((struct dma_fence *)(intptr_t)(e))
#define dev_err(...) ((void)0)
#define system_dfl_wq NULL
#define msecs_to_jiffies(x) (x)
#define mutex_lock(p) do { assert(!*(p)); *(p)=1; } while (0)
#define mutex_unlock(p) do { assert(*(p)); *(p)=0; } while (0)
#define spin_lock_irqsave(p,f) do { (f)=0; mutex_lock(p); } while (0)
#define spin_unlock_irqrestore(p,f) do { (void)(f); mutex_unlock(p); } while (0)
#define dma_wmb() ((void)0)
#define dma_rmb() ((void)0)
#define drm_exec_until_all_locked(e) for (int once=1;once;once=0)
#define drm_exec_retry_on_contention(e) ((void)(e))
struct dma_fence { u64 seqno; int refs, error; bool signaled, heap; };
struct dma_resv { bool locked, producer; unsigned waits, reads, writes; int last_usage,wait_usage; struct dma_fence *last,*prior_read,*prior_write; };
struct dma_resv_iter { struct dma_resv *resv; unsigned index; };
static struct dma_fence *next_write_fence(struct dma_resv_iter *c)
{
    assert(c->resv->locked);
    while(c->index<2) {
        struct dma_fence *f=c->index++ ?
            (c->resv->last_usage==DMA_RESV_USAGE_WRITE?c->resv->last:NULL):c->resv->prior_write;
        if(f)return f;
    }
    return NULL;
}
#define dma_resv_for_each_fence(c,r,u,f) \
    for((void)(u),(c)->resv=(r),(c)->index=0,(f)=next_write_fence(c);(f);(f)=next_write_fence(c))
static int dma_fence_get_status(struct dma_fence *f) { return f->signaled?(f->error?f->error:1):0; }
struct drm_gem_object { struct dma_resv *resv; void *vaddr; u64 dma_addr; size_t size; void *import_attach; int refs; };
struct drm_gem_dma_object { void *vaddr; u64 dma_addr; };
struct opengpu_resource_binding { struct drm_gem_object *object; u64 dma,va,size,offset; u32 type,flags; };
struct opengpu_vm { bool enabled; u32 root; u64 owner_cookie; };
struct drm_sched_entity { int unused; };
struct drm_sched_fence { struct dma_fence finished; };
struct drm_sched_job { struct drm_sched_fence *s_fence; struct dma_fence *waits[64]; unsigned wait_count; };
struct opengpu_render_context { struct opengpu_vm vm; u32 id; struct opengpu_resource_binding *bindings[OPENGPU_MAX_RESOURCE_BINDINGS]; struct drm_sched_entity entity; struct dma_fence *last_fence; int refs; };
struct opengpu_sched_dep { struct drm_gem_object *object; int wait_usage,signal_usage; };
struct opengpu_command_events { u32 flags,wait_event,signal_event; };
struct opengpu_buffer { void *cpu; u64 dma; size_t size; };
struct opengpu_kernel_launch { bool buffer_bounds; u32 indirect_base,indirect_bytes,indirect_offset;
    u64 kernel_pc,kernarg; u32 grid[3],local[3];
    bool texture_enabled,storage_enabled,image_enabled,counter_enabled,uniform_enabled,indirect_enabled;
    struct opengpu_compute_texture_command_context texture;
    struct opengpu_storage_command_context storage;
    struct opengpu_image_command_context image;
    struct opengpu_atomic_counter_command_context counter;
    struct opengpu_compute_uniform_command_context uniform;
};
struct opengpu_device { struct {
    void *native_pending_owner;
    struct opengpu_tessellation_joint_completion *joint_pending_completion;
    struct opengpu_private_snapshot *feedback_owner;
    struct opengpu_protected_tessellation_joint_geometry_profile joint_geometry;
    struct opengpu_tessellation_joint_geometry_completion *joint_geometry_pending_completion;
    u32 joint_geometry_context,joint_geometry_pass,joint_geometry_generation;
    struct { bool available; } native_sources;
    u32 native_context,native_pass,native_generation;
    bool compute_texture_transport,compute_storage_transport,compute_image_transport,compute_counter_transport,compute_uniform_transport,compute_indirect_transport,wedged,reset_pending;
    bool native_compressed_texture_formats;
    bool native_packed_stencil;
    bool native_texture_gather;
    bool native_texture_multisample;
    bool native_interleaved_multisample;
    u32 capabilities,compute_resource_flags,unified_command_id,unified_opcode,aborting;
    u32 unified_completion_delay_ms,active_completion_delay_ms;
    u64 regs_size,unified_expected_bytes,unified_owner_cookie,fence_context,fence_seqno;
    int submit_lock,fence_lock,timeout_work,completion_work,poll_work;
    struct dma_fence *unified_fence,*companion_fence,*active_fence;
    u32 companion_command_id;bool unified_pair,fault_history;
    struct { u64 device_cycles; bool device_cycles_valid; struct opengpu_native_completion native; bool native_valid; struct opengpu_tessellation_completion tessellation; bool tessellation_valid; bool joint_geometry_valid; struct opengpu_tessellation_joint_geometry_completion joint_geometry; int error; u32 flags,status; } last_fault;
    struct opengpu_compute_local_limits compute_local_limits;
    struct opengpu_compute_shared_limits compute_shared_limits;
} hw;struct {int admission_lock;} compute; u32 regs[512],captured[8],active_root; unsigned kicks,pops,uniform_writes,invalidations; };
enum { OPENGPU_SCHED_COMPUTE=1,OPENGPU_SCHED_TESSELLATION=7,OPENGPU_SCHED_NATIVE_BINNED=8, OPENGPU_SCHED_PROTECTED_TESSELLATION=9 };
struct opengpu_job_temporary_mapping { u64 va; size_t size; };
struct opengpu_sched_job {
    struct drm_sched_job base; struct opengpu_device *gpu; const struct opengpu_vm *vm;
    struct opengpu_render_context *context; int type;
    void *native_owner;u32 native_job_segment;
    struct opengpu_buffer shader,texture_records,storage_records,image_records,counter_records,uniform_snapshot,indirect_snapshot;
    struct opengpu_resource_binding counter_source;
    struct opengpu_buffer depth,vertex_shader,render_desc,commands;
    struct opengpu_kernel_launch kernel; struct opengpu_command_events events;
    struct drm_gem_object **objects; u32 object_count;
    struct opengpu_job_temporary_mapping temporary_mappings[OPENGPU_MAX_TEMP_MAPPINGS]; u32 temporary_mapping_count;
};
#ifndef OPENGPU_FLOW_HANDLES
#define OPENGPU_FLOW_HANDLES 64
#endif
struct opengpu_file { int lock; struct opengpu_render_context *context; struct drm_gem_object *handles[OPENGPU_FLOW_HANDLES]; };
struct drm_device { struct opengpu_device *dev; };
struct drm_file { struct opengpu_file *driver_priv; u64 client_id; };
struct drm_syncobj { struct dma_fence *fence; };
struct drm_exec { struct dma_resv *locked[64]; unsigned count; };
struct opengpu_fence { struct dma_fence base; };
static unsigned buffers,allocation,fail_allocation,mapping,unmaps,queued_count,read_signals,peak_locks,heap_allocation,fail_heap;
static int map_error,unmap_error,invalidate_error,copy_error,input_error,wait_error,enqueue_error,dep_error;
static struct opengpu_sched_job *queued[128];
static struct drm_syncobj input_sync,output_sync;
static struct drm_gem_object *fail_wait_object;
static unsigned input_gets,input_waits,input_puts;
static struct opengpu_device *wait_device;
static struct drm_gem_object *indirect_wait_object;
static const void *indirect_copy_source;
static unsigned indirect_copies;
static void *observe_copy(void *dest,const void *source,size_t bytes)
{
    if(source==indirect_copy_source){assert(bytes==12);indirect_copies++;}
    return memcpy(dest,source,bytes);
}
static const int opengpu_fence_ops;
static void *kzalloc(size_t n,int f) { (void)f;heap_allocation++;return heap_allocation==fail_heap?NULL:calloc(1,n); }
#define kvzalloc kzalloc
#define kfree free
#define kvfree free
static void *kcalloc(size_t n,size_t z,int f) { return kzalloc(n*z,f); }
static struct dma_fence *dma_fence_get(struct dma_fence *f) { if(f){assert(f->refs>0);f->refs++;} return f; }
static void dma_fence_put(struct dma_fence *f) { if(f){assert(f->refs>0); if(f==input_sync.fence)input_puts++; if(!--f->refs && f->heap)free(f);} }
static void dma_fence_init(struct dma_fence *f,const int *o,int *l,u64 c,u64 s)
{ (void)o;(void)l;(void)c;*f=(struct dma_fence){.seqno=s,.refs=1,.heap=true}; }
static void dma_fence_set_error(struct dma_fence *f,int e) { f->error=e; }
static struct opengpu_device *signal_device;
static void dma_fence_signal_locked(struct dma_fence *f)
{ assert(signal_device->pops && !(signal_device->regs[GPU_REG_UCMD_STATUS/4]&GPU_UCMD_STATUS_COMPLETION)); assert(!f->signaled); f->signaled=true; }
static struct opengpu_device *dev_get_drvdata(struct opengpu_device *d) { return d; }
static struct drm_gem_object *drm_gem_object_lookup(struct drm_file *f,u32 h)
{ struct drm_gem_object *o=h<ARRAY_SIZE(f->driver_priv->handles)?f->driver_priv->handles[h]:NULL; if(o)o->refs++; return o; }
static void drm_gem_object_put(struct drm_gem_object *o) { assert(o->refs>0);o->refs--; }
static void drm_gem_object_get(struct drm_gem_object *o) { assert(o->refs>0);o->refs++; }
static struct drm_gem_dma_object *to_drm_gem_dma_obj(struct drm_gem_object *o) { return (struct drm_gem_dma_object *)&o->vaddr; }
static enum opengpu_backing_kind opengpu_gem_backing_step(const void *p,const void **next)
{ const struct drm_gem_object *o=p;if(o->import_attach){*next=o->import_attach;return OPENGPU_BACKING_FOREIGN;}return OPENGPU_BACKING_LOCAL; }
#include "uniform_gem.inc"
static int opengpu_gem_backings_disjoint(struct drm_gem_object *const *o,unsigned n)
{ for(unsigned i=0;i<n;i++)for(unsigned j=0;j<i;j++)if(o[i]==o[j])return -EINVAL;return 0; }
static int copy_from_user(void *d,const void *s,size_t z) { if(copy_error)return 1;memcpy(d,s,z);return 0; }
static const void *memchr_inv(const void *p,int v,size_t n) { const u8 *b=p;while(n--){if(*b!=(u8)v)return b;b++;}return NULL; }
static struct opengpu_render_context *opengpu_context_lookup(struct opengpu_file *f,u32 id) { return id==f->context->id?f->context:NULL; }
#include "opengpu_storage_slot.h"
#include "binding_lookup_under_test.inc"
static void opengpu_context_get(struct opengpu_render_context *c) { assert(c->refs>0);c->refs++; }
static void opengpu_context_put(struct opengpu_render_context *c) { assert(c->refs>0);c->refs--; }
#include "uniform_events.inc"
static struct drm_syncobj *drm_syncobj_find(struct drm_file *f,u32 h) { (void)f;return h==2?&output_sync:NULL; }
static void drm_syncobj_put(struct drm_syncobj *s) { (void)s; }
static int drm_syncobj_find_fence(struct drm_file *f,u32 h,u64 p,u64 flags,struct dma_fence **out)
{ (void)f;assert(!p&&!flags);input_gets++;if(input_error)return input_error;if(h!=1)return -ENOENT;*out=dma_fence_get(input_sync.fence);return 0; }
static int opengpu_hw_fence_wait(struct opengpu_device *g,struct dma_fence *f,unsigned t,bool i)
{ assert(!g->hw.submit_lock&&!g->hw.fence_lock);assert(f==input_sync.fence&&t==OPENGPU_DRAW_WAIT_MS+100&&i);input_waits++;if(wait_error)return wait_error;f->signaled=true;return f->error; }
static void drm_exec_init(struct drm_exec *e,int f,int n) { (void)f;(void)n;memset(e,0,sizeof(*e)); }
static int drm_exec_prepare_obj(struct drm_exec *e,struct drm_gem_object *o,int n)
{ (void)n;for(unsigned i=0;i<e->count;i++)if(e->locked[i]==o->resv)return 0;assert(!o->resv->locked&&e->count<ARRAY_SIZE(e->locked));o->resv->locked=true;e->locked[e->count++]=o->resv;if(e->count>peak_locks)peak_locks=e->count;return 0; }
static void drm_exec_fini(struct drm_exec *e) { for(unsigned i=0;i<e->count;i++){assert(e->locked[i]->locked);e->locked[i]->locked=false;} }
static int opengpu_wait_reservation(struct drm_gem_object *o,int usage)
{
    assert(!wait_device->hw.submit_lock&&!wait_device->hw.fence_lock);
    assert(o->resv->locked&&usage==DMA_RESV_USAGE_WRITE);o->resv->waits++;
    if(o==fail_wait_object)return -EIO;
    if(wait_error)return wait_error;
    /* The producer completes while the wait is in progress. */
    if(o->resv->producer){
        if(o==indirect_wait_object){u32 values[3]={2,1,1};memcpy((u8 *)o->vaddr+4092,values,sizeof(values));}
        else memset(o->vaddr,0xa5,o->size);
        o->resv->producer=false;
    }
    if(o==indirect_wait_object){
        if(o->resv->prior_write)o->resv->prior_write->signaled=true;
        if(o->resv->last_usage==DMA_RESV_USAGE_WRITE&&o->resv->last)o->resv->last->signaled=true;
    }
    return 0;
}
static int opengpu_buffer_alloc(struct opengpu_device *g,struct opengpu_buffer *b,size_t z)
{ (void)g;allocation++;if(fail_allocation==allocation)return -ENOMEM;b->cpu=calloc(1,z);if(!b->cpu)return -ENOMEM;b->dma=0x10000000ULL+allocation*0x40000ULL;b->size=z;buffers++;return 0; }
static void opengpu_buffer_free(struct opengpu_device *g,struct opengpu_buffer *b)
{ (void)g;if(b->cpu){assert(buffers);buffers--;free(b->cpu);memset(b,0,sizeof(*b));} }
static int drm_sched_job_init(struct drm_sched_job *j,struct drm_sched_entity *e,int c,struct opengpu_file *f,u64 id)
{ (void)e;(void)c;(void)f;(void)id;j->s_fence=calloc(1,sizeof(*j->s_fence));assert(j->s_fence);j->s_fence->finished=(struct dma_fence){.seqno=queued_count+1,.refs=1,.heap=true};return 0; }
static void drm_sched_job_cleanup(struct drm_sched_job *j)
{ for(unsigned i=0;i<j->wait_count;i++)dma_fence_put(j->waits[i]);j->wait_count=0;/* Model scheduler cancellation/error completion before retirement. */j->s_fence->finished.signaled=true;dma_fence_put(&j->s_fence->finished);j->s_fence=NULL; }
static int drm_sched_job_add_syncobj_dependency(struct drm_sched_job *j,struct drm_file *f,u32 id,int p)
{ (void)j;(void)f;(void)id;(void)p;assert(!"uniform input fence was looked up twice");return -EINVAL; }
static int drm_sched_job_add_resv_dependencies(struct drm_sched_job *j,struct dma_resv *r,int usage)
{
    assert(r->locked);assert(usage==DMA_RESV_USAGE_READ||usage==DMA_RESV_USAGE_WRITE);
    r->wait_usage=usage;
    if(dep_error)return dep_error;
    struct dma_fence *fences[]={r->prior_write,usage==DMA_RESV_USAGE_READ?r->prior_read:NULL,
        usage==DMA_RESV_USAGE_READ||r->last_usage==DMA_RESV_USAGE_WRITE?r->last:NULL};
    for(unsigned i=0;i<ARRAY_SIZE(fences);i++) {
        if(!fences[i]||fences[i]->signaled)continue;
        unsigned n;for(n=0;n<j->wait_count;n++)if(j->waits[n]==fences[i])break;
        if(n<j->wait_count)continue;
        assert(j->wait_count<ARRAY_SIZE(j->waits));j->waits[j->wait_count++]=dma_fence_get(fences[i]);
    }
    return 0;
}
static void drm_sched_job_arm(struct drm_sched_job *j) { (void)j; }
static void drm_syncobj_replace_fence(struct drm_syncobj *s,struct dma_fence *f) { dma_fence_put(s->fence);s->fence=dma_fence_get(f); }
static void dma_resv_add_fence(struct dma_resv *r,struct dma_fence *f,int usage)
{ assert(r->locked);if(usage==DMA_RESV_USAGE_READ){assert(!r->producer);r->reads++;read_signals++;}else {assert(usage==DMA_RESV_USAGE_WRITE);r->writes++;}r->last_usage=usage;dma_fence_put(r->last);r->last=dma_fence_get(f); }
static void drm_sched_entity_push_job(struct drm_sched_job *b)
{ assert(!enqueue_error&&queued_count<ARRAY_SIZE(queued));queued[queued_count++]=(struct opengpu_sched_job *)b; }
static int opengpu_mmu_vm_unmap(struct opengpu_device *g,struct opengpu_vm *v,u64 a,size_t z)
;
static void opengpu_tessellation_job_release(struct opengpu_sched_job *j) { (void)j;assert(0); }
static struct opengpu_sched_job *opengpu_sched_job_from_base(struct drm_sched_job *b) { return (struct opengpu_sched_job *)b; }
static int opengpu_private_snapshot_retire(void *owner){(void)owner;assert(0);return -EINVAL;}
int opengpu_admission_job_prepare(struct opengpu_sched_job *j){(void)j;return 0;}
void opengpu_admission_job_abort(struct opengpu_sched_job *j){(void)j;}
void opengpu_admission_job_armed(struct opengpu_sched_job *j){(void)j;}
void opengpu_admission_job_retired(struct opengpu_sched_job *j){(void)j;}
static struct dma_fence *opengpu_native_binned_job_run(struct opengpu_sched_job *job)
{(void)job;assert(0);return ERR_PTR(-EINVAL);}
#include "uniform_retire.inc"
static int opengpu_mmu_vm_map(struct opengpu_device *g,struct opengpu_vm *v,u64 a,u64 p,size_t z,u32 policy)
;
static struct { u32 root; u64 va,pa,size; bool live,readonly; } vm_maps[512];
static unsigned vm_map_count,fail_map_at;
static int opengpu_mmu_vm_map(struct opengpu_device *g,struct opengpu_vm *v,u64 a,u64 p,size_t z,u32 policy)
{
    (void)g;assert(v->enabled&&a&&p&&z&&policy==OPENGPU_MMU_POLICY_UNCACHED);mapping++;
    if(map_error)return map_error;
    if(fail_map_at==mapping)return -ENOMEM;
    for(unsigned i=0;i<vm_map_count;i++)if(vm_maps[i].live&&vm_maps[i].root==v->root)
        assert(a+z<=vm_maps[i].va||vm_maps[i].va+vm_maps[i].size<=a);
    assert(vm_map_count<ARRAY_SIZE(vm_maps));
    vm_maps[vm_map_count].root=v->root;vm_maps[vm_map_count].va=a;
    vm_maps[vm_map_count].pa=p;vm_maps[vm_map_count].size=z;
    vm_maps[vm_map_count++].live=true;return 0;
}
static int snapshot_map_error;
static int opengpu_mmu_vm_map_snapshot(struct opengpu_device *g,struct opengpu_vm *v,u64 a,u64 p,size_t z,u32 policy)
{
    if(snapshot_map_error)return snapshot_map_error;
    int ret=opengpu_mmu_vm_map(g,v,a,p,z,policy);
    if(!ret)vm_maps[vm_map_count-1].readonly=true;
    return ret;
}
static int snapshot_verify_error;
static int opengpu_mmu_verify_snapshot_locked(struct opengpu_device *g,const struct opengpu_vm *v,u64 a,u64 p,size_t z)
{
    assert(g->hw.submit_lock&&v&&v->enabled);
    if(snapshot_verify_error)return snapshot_verify_error;
    bool found=false;
    for(unsigned i=0;i<vm_map_count;i++)if(vm_maps[i].live&&vm_maps[i].root==v->root) {
        if(vm_maps[i].va==a&&vm_maps[i].pa==p&&vm_maps[i].size==z&&vm_maps[i].readonly)found=true;
        if(!vm_maps[i].readonly&&p<vm_maps[i].pa+vm_maps[i].size&&vm_maps[i].pa<p+z)return -EACCES;
    }
    return found?0:-EFAULT;
}
static int opengpu_mmu_vm_unmap(struct opengpu_device *g,struct opengpu_vm *v,u64 a,size_t z)
{
    (void)g;assert(v->enabled&&a&&z);unmaps++;if(unmap_error)return unmap_error;
    u64 lo=a&~4095ull,hi=(a+z+4095ull)&~4095ull;
    for(unsigned i=0;i<vm_map_count;i++)if(vm_maps[i].live&&vm_maps[i].root==v->root&&
        vm_maps[i].va>=lo&&vm_maps[i].va+vm_maps[i].size<=hi)vm_maps[i].live=false;
    return 0;
}
static int opengpu_binding_map_code(struct opengpu_device *g,struct opengpu_render_context *c,u64 p,size_t z,unsigned slot,u64 *a)
{ (void)g;assert(c->vm.enabled&&p&&z&&slot==1);*a=0xc0400000u;return 0; }
static struct dma_fence *opengpu_tessellation_job_run(struct opengpu_sched_job *j) { (void)j;assert(0);return NULL; }
static struct dma_fence *opengpu_protected_tessellation_job_run(struct opengpu_sched_job *j) {(void)j;return ERR_PTR(-EOPNOTSUPP);}
static int opengpu_hw_unified_quiesce_timeout(struct opengpu_device *g) { return g->hw.unified_fence||g->hw.active_fence||g->hw.aborting?-EBUSY:0; }
/* This fixture has no private native owner; actual lease waiting is covered
 * by the snapshot admission/retirement fixture. */
static int opengpu_hw_snapshot_submission_lock(struct opengpu_device *g)
{ mutex_lock(&g->hw.submit_lock); return 0; }
static int opengpu_hw_wait_idle_locked(struct opengpu_device *g) { assert(g->hw.submit_lock);return 0; }
static int opengpu_hw_activate_vm_locked(struct opengpu_device *g,const struct opengpu_vm *v) { assert(g->hw.submit_lock&&v&&v->enabled);g->active_root=v->root;return 0; }
static u32 opengpu_reg_read(struct opengpu_device *g,u32 a) { assert(a/4<ARRAY_SIZE(g->regs));return g->regs[a/4]; }
static void opengpu_reg_write(struct opengpu_device *g,u32 a,u32 v)
{ assert(a/4<ARRAY_SIZE(g->regs));if(a==GPU_REG_UCMD_COMPLETION_POP){assert(g->hw.fence_lock&&v==1);g->pops++;g->regs[GPU_REG_UCMD_STATUS/4]=GPU_UCMD_STATUS_READY;}else g->regs[a/4]=v;if(a>=0x440&&a<0x460)g->uniform_writes++; }
static u32 opengpu_mmio_read_callback(void *g,u32 a) { return opengpu_reg_read(g,a); }
/* Keep the mock MMIO boundary opaque, like the kernel's iowrite32 call. */
static __attribute__((noinline)) void opengpu_mmio_write_callback(void *g,u32 a,u32 v) { opengpu_reg_write(g,a,v); }
static u32 opengpu_next_job_id(struct opengpu_device *g) { return g->kicks+1; }
static void opengpu_hw_unified_kick(struct opengpu_device *g,struct dma_fence *f)
{ assert(g->hw.submit_lock&&f==g->hw.unified_fence);for(unsigned i=0;i<8;i++)g->captured[i]=g->regs[0x440/4+i];g->kicks++; }
static u64 dma_fence_context_alloc(unsigned n) { assert(n==1);return 2; }
static void mod_delayed_work(void *q,int *w,u32 d);
#define OPENGPU_HW_POLL_INTERVAL_MS 5
#include "uniform_submit.inc"
static bool opengpu_hw_execution_busy(struct opengpu_device *g) { return g->hw.unified_fence!=NULL; }
static int opengpu_hw_invalidate_buffer_locked(struct opengpu_device *g,const struct opengpu_buffer *b)
{ assert(g->hw.submit_lock&&b&&b->cpu);g->invalidations++;return invalidate_error; }
#include "uniform_hw.inc"
#include "uniform_job.inc"
static void opengpu_hw_record_fault_locked(struct opengpu_device *g,int error,u32 flags,u32 actual_id,u32 opcode,u32 expected_id,u32 expected_opcode,u32 status,u64 processed,u64 expected,u64 owner_cookie)
{ (void)owner_cookie;assert(actual_id==expected_id&&opcode==expected_opcode&&processed==expected);g->hw.last_fault.error=error;g->hw.last_fault.flags=flags;g->hw.last_fault.status=status; }
static void cancel_delayed_work(int *w) { *w=0; }
static void mod_delayed_work(void *q,int *w,u32 d) { (void)q;*w=(int)d; }
#include "uniform_drain.inc"
#undef memcpy
#define memcpy observe_copy
#include "uniform_ioctl.inc"
#undef memcpy

static u32 word(const void *p,unsigned i) { const u8 *b=(const u8 *)p+4*i;return b[0]|(u32)b[1]<<8|(u32)b[2]<<16|(u32)b[3]<<24; }
static void release_fence(struct dma_fence **f) { dma_fence_put(*f);*f=NULL; }
static bool scheduler_ready(struct opengpu_sched_job *j)
{ for(unsigned i=0;i<j->base.wait_count;i++)if(!j->base.waits[i]->signaled)return false;return true; }
#ifndef OPENGPU_FLOW_REAL_WORD_EXECUTION
static u32 *mapped_counter_words(struct opengpu_sched_job *j)
{
    const struct opengpu_resource_binding *s=&j->counter_source;
    assert(s->object&&j->kernel.counter_enabled);
    assert(word(j->counter_records.cpu,OPENGPU_STORAGE_DESCRIPTOR_BASE_WORD)==s->va);
    assert(word(j->counter_records.cpu,OPENGPU_STORAGE_DESCRIPTOR_LIMIT_WORD)==s->va+s->size);
    for(unsigned i=0;i<vm_map_count;i++)if(vm_maps[i].live&&vm_maps[i].root==j->vm->root&&
        s->va>=vm_maps[i].va&&s->va+s->size<=vm_maps[i].va+vm_maps[i].size) {
        u64 pa=vm_maps[i].pa+s->va-vm_maps[i].va;
        assert(pa==s->object->dma_addr+s->offset&&pa+s->size<=s->object->dma_addr+s->object->size);
        return (u32 *)((u8 *)s->object->vaddr+pa-s->object->dma_addr);
    }
    assert(!"counter source has no live original-GEM mapping");return NULL;
}
#endif
static void finish(struct opengpu_device *g,struct opengpu_sched_job *j,int error)
{
    assert(scheduler_ready(j));
    struct dma_fence *hw=opengpu_job_run(j);
    assert((intptr_t)hw>0&&!hw->signaled&&g->active_root==j->context->vm.root);
    if(j->kernel.uniform_enabled) {
        struct opengpu_kernarg_va_plan plan;
        assert(!opengpu_command_va_plan(j->uniform_snapshot.dma,j->uniform_snapshot.size,
            OPENGPU_COMPUTE_UNIFORM_SNAPSHOT_SLOT,4096,&plan));
        unsigned found=0;
        for(unsigned i=0;i<vm_map_count;i++) if(vm_maps[i].live&&vm_maps[i].root==j->vm->root&&vm_maps[i].va==plan.va_page) {
            assert(vm_maps[i].readonly&&vm_maps[i].pa==plan.pa_page&&vm_maps[i].size==plan.span);found++;
        }
        assert(found==1);
    }
    if(j->kernel.indirect_enabled) {
        unsigned found=0;
        for(unsigned i=0;i<vm_map_count;i++)if(vm_maps[i].live&&vm_maps[i].root==j->vm->root&&
            vm_maps[i].va==j->kernel.indirect_base) {
            assert(vm_maps[i].readonly&&vm_maps[i].pa==j->indirect_snapshot.dma&&
                vm_maps[i].size==j->indirect_snapshot.size);found++;
        }
        assert(found==1);
    }
    unsigned pinned=buffers,refs=j->objects[j->object_count-1]->refs;
#ifndef OPENGPU_FLOW_REAL_WORD_EXECUTION
    if(j->counter_source.object&&(!j->kernel.indirect_enabled||
        (j->kernel.grid[0]&&j->kernel.grid[1]&&j->kernel.grid[2]))) {
        /* Explicit device-reply model: resolve the actual mapped VA to the
         * original GEM, then update it before completion. This is not RTL. */
        u32 *values=mapped_counter_words(j);
        for(unsigned i=0;i<j->counter_source.size/4;i++)values[i]++;
        assert(j->counter_source.object->refs>=2&&!j->base.s_fence->finished.signaled);
    }
#endif
    for(unsigned n=0;n<7;n++){assert(!opengpu_hw_unified_drain(g));assert(buffers==pinned&&j->objects[j->object_count-1]->refs== (int)refs);}
    g->regs[GPU_REG_UCMD_STATUS/4]|=GPU_UCMD_STATUS_COMPLETION;
    u32 opcode=g->hw.unified_opcode;
    g->regs[GPU_REG_UCMD_COMPLETION/4]=g->hw.unified_command_id|((opcode&7u)<<8)|((opcode>>3)<<16)|
        (error?(GPU_UCMD_KERNEL_EXECUTION_FAILED<<11):(1u<<15));
    /* Retain a visible software completion without POP; another root cannot
     * stage a command over it, and no backing is released. */
    for(unsigned n=0;n<7;n++) {
        struct dma_fence *rejected=NULL;u32 root=g->active_root;
        mutex_lock(&g->hw.submit_lock);
        assert(opengpu_hw_unified_submit_locked(g,&j->kernel,NULL,opcode,
            0,0,0,0,0,0,0,0,0,0,j->vm,0,NULL,&rejected)==-EBUSY&&!rejected);
        mutex_unlock(&g->hw.submit_lock);
        assert(!hw->signaled&&g->active_root==root&&buffers==pinned&&j->objects[j->object_count-1]->refs==(int)refs);
    }
    signal_device=g;
    assert(opengpu_hw_unified_drain(g)&&hw->signaled&&hw->error==error);
    if(error)assert(g->hw.last_fault.status==GPU_UCMD_KERNEL_EXECUTION_FAILED&&g->hw.last_fault.flags==OPENGPU_FAULT_COMPLETION_ERROR);
    assert(buffers==pinned&&(!j->kernel.uniform_enabled||j->uniform_snapshot.cpu));
    dma_fence_put(hw);
    /* Model the DRM scheduler transferring the hardware result to finished. */
    j->base.s_fence->finished.error=error;j->base.s_fence->finished.signaled=true;
    opengpu_sched_free_job(&j->base);
}

/* Real combined ioctl/scheduler/retirement with eight independent backings.
 * PTE implementation is exercised separately by opengpu_mmu_test. */
static void independent_image_backings(struct drm_device *drm, struct drm_file *file,
    struct opengpu_render_context *context, struct drm_opengpu_compute_counter_resources full)
{
    struct opengpu_device *g=drm->dev;
    struct drm_opengpu_compute_image_resources command={.launch=full.launch,
        .textures=full.textures,.texture_count=full.texture_count};
    /* The original program uses GUM1, absent from this plain resources ioctl.
     * Its existing CEASE entry tests metadata/dependency ownership only. */
    command.launch.shader_offset=5*sizeof(u32);
    command.launch.in_syncobj=0; /* Reservation dependencies remain active. */
    assert(((u32 *)context->bindings[0]->object->vaddr)[5]==OPENGPU_SHADER_CEASE);
    memcpy(command.bindings,full.bindings,sizeof(command.bindings));
    struct dma_resv reservations[4]={0};
    struct drm_gem_object objects[4]={0};
    struct opengpu_resource_binding backings[4]={0};
    const u64 bytes=128ull*1024*1024;
    u32 flags=g->hw.compute_resource_flags;
    g->hw.compute_resource_flags|=OPENGPU_COMPUTE_RESOURCE_IMAGE_COMMANDS|
        OPENGPU_COMPUTE_RESOURCE_BUFFER_IMAGE_SIZE_V1;
    for (unsigned i=0;i<4;i++) {
        objects[i]=(struct drm_gem_object){.resv=&reservations[i],.refs=1,
            .size=bytes+4096,.dma_addr=0x70000000ull+i*0x09000000ull};
        struct opengpu_kernarg_va_plan plan;
        assert(!opengpu_image_backing_va_plan(objects[i].dma_addr+0xf00,bytes,i,4096,&plan));
        backings[i]=(struct opengpu_resource_binding){.object=&objects[i],
            .dma=objects[i].dma_addr+0xf00,.offset=0xf00,.size=bytes,
            .va=plan.va,.type=OPENGPU_RESOURCE_COMPUTE_STORAGE};
        assert(!context->bindings[38+i]);context->bindings[38+i]=&backings[i];
        command.images[i]=(struct drm_opengpu_compute_image_view){.slot=39+i,
            .flags=i&1?OPENGPU_COMPUTE_IMAGE_WRITE:OPENGPU_COMPUTE_IMAGE_READ,
            .target=5,.storage_format=OPENGPU_TEXTURE_FORMAT_R32UI,
            .image_format=OPENGPU_TEXTURE_FORMAT_R32UI,.buffer_texels=33554432,
            .buffer_bytes=bytes,.height=1,.depth=1,.layers=1};
        assert(!opengpu_binding_lookup(context,39+i,OPENGPU_RESOURCE_COMPUTE_STORAGE));
        assert(opengpu_image_binding_lookup(context,39+i)==&backings[i]);
    }
    unsigned before=queued_count;
    command.bindings[0].slot=39;
    assert(opengpu_compute_image_resources_ioctl(drm,&command,file)==-EINVAL && queued_count==before && !buffers);
    command.bindings[0]=full.bindings[0];
    struct drm_opengpu_compute_counter_resources bad_counter={.launch=full.launch,
        .counter={.slot=39,.count=1}};
    assert(opengpu_compute_counter_resources_ioctl(drm,&bad_counter,file)==-EINVAL && queued_count==before && !buffers);
    for (unsigned mode=0;mode<3;mode++) {
        if (mode==0) {
            g->hw.capabilities&=~GPU_CAP_PROTECTED_VM_STATE;
            assert(opengpu_compute_image_resources_ioctl(drm,&command,file)==-EOPNOTSUPP && queued_count==before && !buffers);
            g->hw.capabilities|=GPU_CAP_PROTECTED_VM_STATE;
            fail_allocation=allocation+2;
            int failed=opengpu_compute_image_resources_ioctl(drm,&command,file);
            if (failed!=-ENOMEM || queued_count!=before || buffers)
                fprintf(stderr,"independent image allocation failure ret=%d queued=%u/%u buffers=%u allocation=%u/target%u\n",
                    failed,queued_count,before,buffers,allocation,fail_allocation);
            assert(failed==-ENOMEM && queued_count==before && !buffers);
            fail_allocation=0;
        }
        assert(!opengpu_compute_image_resources_ioctl(drm,&command,file));
        struct opengpu_sched_job *job=queued[queued_count-1];
        assert(job->object_count==41 && context->refs==2);
        for (unsigned i=0;i<job->object_count;i++) for (unsigned j=0;j<i;j++)
            assert(job->objects[i]!=job->objects[j]);
        for (unsigned i=0;i<4;i++) {
            const u8 *r=(u8 *)job->image_records.cpu+i*256;
            assert(objects[i].refs==2 && reservations[i].last==&job->base.s_fence->finished);
            assert(word(r,22)==backings[i].va && word(r,23)==backings[i].va+bytes && !word(r,24));
            assert(word(r,38)==33554432 && word(r,39)==bytes && !word(r,40));
            assert(word(r,10)==!(i&1) && word(r,11)==!!(i&1));
            assert(reservations[i].reads==(i&1?0:mode+1) && reservations[i].writes==(i&1?mode+1:0));
            assert(word((u8 *)job->storage_records.cpu+i*64,11)-word((u8 *)job->storage_records.cpu+i*64,10)==bytes);
        }
        assert(word((u8 *)job->texture_records.cpu+128+31*64,0)==0x47584201u);
        if (mode==1) {
            job->base.s_fence->finished.signaled=true;
            job->base.s_fence->finished.error=-ECANCELED;
            opengpu_sched_free_job(&job->base);
        } else finish(g,job,mode==0?-EIO:0);
        assert(!buffers && context->refs==1);
        for (unsigned i=0;i<4;i++) assert(objects[i].refs==1 && !reservations[i].locked);
    }
    for (unsigned i=0;i<4;i++) {
        context->bindings[38+i]=NULL;release_fence(&reservations[i].last);
    }
    g->hw.compute_resource_flags=flags;
    puts("independent image backings: 4x128MiB SSBO +4x128MiB images +32textures,41refs,RO/WO fences/fault/cancel/fresh retirement PASS (mock kernel/MMIO; no GPU execution)");
}

static const u32 bounds_features = OPENGPU_COMPUTE_RESOURCE_BUFFER_BOUNDS_V1 |
    OPENGPU_COMPUTE_RESOURCE_STORAGE_COMMANDS | OPENGPU_COMPUTE_RESOURCE_ATOMIC_COUNTER_COMMANDS |
    OPENGPU_COMPUTE_RESOURCE_UNIFORM_COMMANDS;
#include "compute_indirect_v2_test.h"

static void indirect_cases(struct drm_device *drm,struct drm_file *file,
    struct opengpu_render_context *context,struct drm_opengpu_compute_counter_source_resources full)
{
    struct opengpu_device *g=drm->dev;struct opengpu_file *rf=file->driver_priv;
    const u32 producer_groups[3][3]={{2,1,1},{0,UINT32_MAX,UINT32_MAX},{3,1,1}};
    for(unsigned i=0;i<3;i++) {
        u32 code[512];unsigned n=opg_indirect_producer(code,producer_groups[i]);assert(n);
        assert(opengpu_compute_shader_validate_words_features(code,n,8192,128,false,false));
        assert(!opengpu_compute_shader_validate_words_features(code,n,4100,128,false,false));
        u32 old=code[3];code[3]=2u<<20|1u<<15|5u<<7|0x33u;
        assert(!opengpu_compute_shader_validate_words_features(code,n,8192,128,false,false));code[3]=old;
        code[0]=0xfe041ee3u;
        assert(!opengpu_compute_shader_validate_words_features(code,n,8192,128,false,false));
    }
    struct opengpu_resource_binding *shader_binding=context->bindings[0];
    struct drm_gem_object *shader=shader_binding->object;
    void *old_code=shader->vaddr;u64 old_binding_bytes=shader_binding->size,old_object_bytes=shader->size;
    u32 full_code[512];assert(opg_shared_program(full_code,false,0xa1100000u,NULL)==512);
    shader->vaddr=full_code;shader_binding->size=shader->size=sizeof(full_code);
    u32 old_caps=g->hw.capabilities,old_flags=g->hw.compute_resource_flags;
    struct opengpu_compute_shared_limits old_shared=g->hw.compute_shared_limits;
    g->hw.capabilities|=GPU_CAP_COMPUTE_SCALAR_FPU;
    g->hw.compute_resource_flags|=OPENGPU_COMPUTE_RESOURCE_WORD_ATOMICS |
        OPENGPU_COMPUTE_RESOURCE_IMAGE_ATOMICS | OPENGPU_COMPUTE_RESOURCE_STORAGE_ATOMICS;
    g->hw.compute_shared_limits=(struct opengpu_compute_shared_limits){OPG_SHARED_BASE,16384,16,true};
    struct dma_resv resv={0};u32 data[2048]={0};
    struct drm_gem_object source={.resv=&resv,.dma_addr=0x62000000,.size=sizeof(data),.refs=1,.vaddr=data};
    struct drm_opengpu_compute_indirect_resources request={.resources=full,
        .source={.handle=52,.offset=4092},.max_groups={2,1,1},.version=1};
    memset(request.resources.resources.resources.launch.grid,0,3*sizeof(u32));
    struct drm_opengpu_compute_indirect_resources valid=request;
    struct dma_fence writer={.refs=1},reader={.refs=1};
    resv.prior_write=&writer;resv.prior_read=&reader;resv.producer=true;
    rf->handles[52]=&source;indirect_wait_object=&source;indirect_copy_source=data+1023;
    g->hw.compute_indirect_transport=true;
    unsigned copies=indirect_copies,gets=input_gets;
    assert(!opengpu_compute_indirect_resources_ioctl(drm,&request,file));
    struct opengpu_sched_job *first=queued[queued_count-1];
    assert(first->object_count==52&&peak_locks==53&&source.refs==2&&resv.waits==1);
    assert(writer.signaled&&!reader.signaled&&first->kernel.indirect_enabled);
    assert(first->kernel.grid[0]==2&&first->kernel.grid[1]==1&&first->kernel.grid[2]==1);
    assert(indirect_copies==copies+1&&input_gets==gets+1);
    assert(first->indirect_snapshot.size==8192&&first->kernel.indirect_base==0xb2000000u&&
        first->kernel.indirect_offset==4092&&first->kernel.indirect_bytes==8192);
    assert(!memcmp((u8 *)first->indirect_snapshot.cpu+4092,data+1023,12));
    for(unsigned i=0;i<8192;i++)if(i<4092||i>=4104)assert(!((u8 *)first->indirect_snapshot.cpu)[i]);
    assert(resv.reads==1&&!resv.writes&&resv.last_usage==DMA_RESV_USAGE_READ&&resv.wait_usage==DMA_RESV_USAGE_WRITE);
    for(unsigned i=0;i<first->object_count;i++)for(unsigned j=0;j<i;j++)assert(first->objects[i]!=first->objects[j]);

    /* Two full-capacity jobs retain independent copies/roots; the shared
     * writable resource dependencies, not a guessed enqueue order, serialize. */
    struct opengpu_render_context alternate=*context;alternate.id=2;
    alternate.vm.root=0x80000bbb;alternate.refs=1;alternate.last_fence=NULL;rf->context=&alternate;
    request.resources.resources.resources.launch.context_id=2;
    assert(!opengpu_compute_indirect_resources_ioctl(drm,&request,file));
    struct opengpu_sched_job *second=queued[queued_count-1];
    assert(second->object_count==52&&source.refs==3&&second->vm->root!=first->vm->root);
    assert(second->indirect_snapshot.cpu!=first->indirect_snapshot.cpu&&!scheduler_ready(second));
    request.source.handle=63;request.max_groups[0]=0; /* Caller metadata cannot move either snapshot. */
    finish(g,first,0);assert(source.refs==2&&scheduler_ready(second));
    finish(g,second,-EIO);assert(source.refs==1&&!buffers&&alternate.refs==1);
    assert(g->regs[GPU_REG_UCMD_OPCODE/4]==GPU_UCMD_OP_KERNEL_INDIRECT&&
        g->regs[GPU_REG_UCMD_SOURCE/4]==0xb2000000u&&g->regs[GPU_REG_UCMD_BYTES/4]==8192&&
        g->regs[GPU_REG_UCMD_WIDTH/4]==4092);
    rf->context=context;request=valid;resv.prior_write=resv.prior_read=NULL;
    assert(!reader.signaled&&writer.refs==1&&reader.refs==1);

    /* Full-width empty counts go through the actual op14 MMIO/POP path. */
    data[1023]=0;data[1024]=data[1025]=UINT32_MAX;
    assert(!opengpu_compute_indirect_resources_ioctl(drm,&request,file));
    struct opengpu_sched_job *empty=queued[queued_count-1];
    assert(!empty->kernel.grid[0]&&empty->kernel.grid[1]==UINT32_MAX);
    finish(g,empty,0);assert(!buffers&&source.refs==1);
    data[1023]=2;data[1024]=data[1025]=1;

    unsigned before=queued_count;
    for(unsigned bad=0;bad<23;bad++) {
        request=valid;u64 dma=source.dma_addr;size_t size=source.size;
        struct dma_resv *original_resv=source.resv;struct drm_gem_object *original_handle=rf->handles[52];
        switch(bad) {
        case 0:request.version=0;break;case 1:request.pad[0]=1;break;case 2:request.pad[1]=1;break;
        case 3:request.source.pad=1;break;case 4:request.source.handle=0;break;case 5:request.source.handle=63;break;
        case 6:request.source.offset=2;break;case 7:request.source.offset=8192-8;break;
        case 8:request.source.offset=UINT64_MAX-3;break;case 9:request.max_groups[1]=0;break;
        case 10:request.max_groups[0]=1;break;case 11:request.resources.resources.resources.launch.grid[0]=1;break;
        case 12:source.import_attach=&source;break;case 13:source.dma_addr=0xfffff000u;break;
        case 14:source.dma_addr++;break;case 15:source.size--;break;
        case 16:rf->handles[52]=context->bindings[2]->object;break;
        case 17:source.resv=context->bindings[2]->object->resv;break;
        case 18:source.dma_addr=context->bindings[2]->object->dma_addr-4096;break;
        case 19:g->hw.compute_indirect_transport=false;break;
        case 20:request.resources.pad[2]=1;break;case 21:request.resources.version=0;break;
        case 22:request.resources.resources.resources.launch.local[0]=129;break;
        }
        assert(opengpu_compute_indirect_resources_ioctl(drm,&request,file)<0);
        source.import_attach=NULL;source.dma_addr=dma;source.size=size;source.resv=original_resv;
        rf->handles[52]=original_handle;g->hw.compute_indirect_transport=true;
        assert(queued_count==before&&!buffers&&source.refs==1&&!rf->lock&&!resv.locked);
    }
    request=valid;writer.error=-EIO;writer.signaled=true;resv.prior_write=&writer;
    assert(opengpu_compute_indirect_resources_ioctl(drm,&request,file)==-EIO);
    assert(queued_count==before&&!buffers&&source.refs==1);resv.prior_write=NULL;
    for(unsigned n=1;n<=7;n++) {
        fail_allocation=allocation+n;
        assert(opengpu_compute_indirect_resources_ioctl(drm,&request,file)==-ENOMEM);
        fail_allocation=0;assert(queued_count==before&&source.refs==1&&!buffers);
    }
    for(unsigned n=1;n<=8;n++) {
        fail_heap=heap_allocation+n;
        assert(opengpu_compute_indirect_resources_ioctl(drm,&request,file)==-ENOMEM);
        fail_heap=0;assert(queued_count==before&&source.refs==1&&!buffers);
    }
    dep_error=-EIO;assert(opengpu_compute_indirect_resources_ioctl(drm,&request,file)==-EIO);dep_error=0;
    fail_wait_object=&source;assert(opengpu_compute_indirect_resources_ioctl(drm,&request,file)==-EIO);fail_wait_object=NULL;
    assert(queued_count==before&&source.refs==1&&!buffers);
    for(unsigned n=1;n<=7;n++) {
        assert(!opengpu_compute_indirect_resources_ioctl(drm,&request,file));
        struct opengpu_sched_job *j=queued[queued_count-1];fail_map_at=mapping+n;
        assert(opengpu_job_run(j)==ERR_PTR(-ENOMEM));fail_map_at=0;
        opengpu_sched_free_job(&j->base);assert(!buffers&&source.refs==1);
    }
    assert(!opengpu_compute_indirect_resources_ioctl(drm,&request,file));
    struct opengpu_sched_job *j=queued[queued_count-1];snapshot_verify_error=-EACCES;
    assert(opengpu_job_run(j)==ERR_PTR(-EACCES)&&j->temporary_mapping_count==8);
    snapshot_verify_error=0;opengpu_sched_free_job(&j->base);assert(!buffers&&source.refs==1);
    assert(!opengpu_compute_indirect_resources_ioctl(drm,&request,file));
    j=queued[queued_count-1];opengpu_sched_free_job(&j->base); /* cancel before run */
    assert(!buffers&&source.refs==1&&context->refs==1);
    assert(!opengpu_compute_indirect_resources_ioctl(drm,&request,file));
    j=queued[queued_count-1];unmap_error=-EIO;finish(g,j,0);
    assert(g->hw.wedged&&j->temporary_mapping_count==8&&source.refs==2&&j->indirect_snapshot.cpu);
    /* Explicit external-reset reclamation of the entire quarantined ledger. */
    unmap_error=0;
    for(unsigned i=0;i<j->temporary_mapping_count;i++)assert(!opengpu_mmu_vm_unmap(g,&context->vm,j->temporary_mappings[i].va,j->temporary_mappings[i].size));
    for(unsigned i=0;i<j->object_count;i++)drm_gem_object_put(j->objects[i]);
    free(j->objects);
    opengpu_buffer_free(g,&j->shader);opengpu_buffer_free(g,&j->texture_records);
    opengpu_buffer_free(g,&j->storage_records);opengpu_buffer_free(g,&j->image_records);
    opengpu_buffer_free(g,&j->counter_records);opengpu_buffer_free(g,&j->uniform_snapshot);
    opengpu_buffer_free(g,&j->indirect_snapshot);opengpu_context_put(j->context);free(j);
    g->hw.wedged=false;assert(!buffers&&source.refs==1&&context->refs==1);
    assert(opengpu_hw_unified_result_error(GPU_UCMD_OP_KERNEL_INDIRECT,GPU_INDIRECT_RESULT_BOUNDS)==-ERANGE);
    assert(opengpu_hw_unified_result_error(GPU_UCMD_OP_KERNEL_INDIRECT,GPU_INDIRECT_RESULT_READ_FAILED)==-EIO);
    release_fence(&resv.last);release_fence(&alternate.last_fence);
    rf->handles[52]=NULL;indirect_wait_object=NULL;indirect_copy_source=NULL;
    g->hw.compute_indirect_transport=false;
    shader->vaddr=old_code;shader_binding->size=old_binding_bytes;shader->size=old_object_bytes;
    g->hw.capabilities=old_caps;g->hw.compute_resource_flags=old_flags;g->hw.compute_shared_limits=old_shared;
    puts("bounded indirect resources: 52refs/53locks, unique12B producer-fenced immutable copy, realop14 staging/POP, zero/fullu32, 8th R-only map, errors/cancel/rollback PASS (mock kernel/MMIO; no GPU execution)");
}

static void counter_source_cases(struct drm_device *drm,struct drm_file *file,
    struct opengpu_render_context *context,struct drm_opengpu_compute_uniform_resources full)
{
    struct opengpu_device *g=drm->dev;struct opengpu_file *rf=file->driver_priv;
    struct dma_resv source_resv={0};
    struct drm_gem_object source={.resv=&source_resv,.dma_addr=0x60000000,
        .size=8192,.refs=1,.vaddr=calloc(1,8192)};
    assert(source.vaddr);rf->handles[51]=&source;
    struct drm_opengpu_compute_counter_source_resources request={.resources=full,
        .source={.offset=60,.handle=51,.count=8},.version=1};
    struct drm_opengpu_compute_counter_source_resources valid=request;
    struct dma_fence writer={.refs=1},reader={.refs=1};
    unsigned get_count=input_gets,wait_count=input_waits,put_count=input_puts;
    source_resv.prior_write=&writer;source_resv.prior_read=&reader;
    u32 *values=(u32 *)((u8 *)source.vaddr+60);
    for(unsigned i=0;i<8;i++)values[i]=1000+i;
    assert(!opengpu_compute_counter_source_resources_ioctl(drm,&request,file));
    struct opengpu_sched_job *first=queued[queued_count-1];
    assert(first->object_count==51&&peak_locks==52&&source.refs==2);
    assert(first->uniform_snapshot.size==204800&&first->counter_source.object==&source);
    assert(first->counter_source.dma==0x6000003c&&first->counter_source.va==0xb1c0003c);
    assert(first->counter_source.size==32&&source_resv.waits==0);
    assert(source_resv.wait_usage==DMA_RESV_USAGE_READ);
    assert(source_resv.last==&first->base.s_fence->finished&&source_resv.writes==1&&!source_resv.reads);
    assert(writer.refs==2&&reader.refs==2&&!scheduler_ready(first));
    for(unsigned i=0;i<first->object_count;i++)for(unsigned j=0;j<i;j++)assert(first->objects[i]!=first->objects[j]);
    for(unsigned i=0;i<13;i++)assert(!memcmp((u8 *)first->uniform_snapshot.cpu+4096+i*16384,
        rf->handles[i+2]->vaddr,rf->handles[i+2]->size));
    assert(word(first->counter_records.cpu,13)==0xb1c00000&&word(first->counter_records.cpu,14)==0xb1c00080);

    /* Same mutable BO, independently retained root/snapshot: the second job
     * must wait for both previous CPU/GPU owners and the first finished fence. */
    struct opengpu_render_context alternate=*context;
    alternate.id=2;alternate.vm.root=0x80000999;alternate.refs=1;alternate.last_fence=NULL;
    request.resources.resources.launch.context_id=2;rf->context=&alternate;
    assert(!opengpu_compute_counter_source_resources_ioctl(drm,&request,file));
    struct opengpu_sched_job *second=queued[queued_count-1];
    assert(second->object_count==51&&second->vm==&alternate.vm&&source.refs==3&&!scheduler_ready(second));
    assert(input_gets==get_count+2&&input_waits==wait_count+2&&input_puts==put_count+2);
    assert(first->uniform_snapshot.cpu!=second->uniform_snapshot.cpu);
    /* A later read-only texture consumer uses the same original reservation,
     * waits the second WRITE fence and publishes READ while the jobs are held. */
    struct opengpu_resource_binding *old_texture=context->bindings[2],consumer_view=*old_texture;
    consumer_view.object=&source;consumer_view.dma=source.dma_addr;consumer_view.size=source.size;
    context->bindings[2]=&consumer_view;rf->context=context;
    assert(!opengpu_compute_uniform_resources_ioctl(drm,&full,file));
    struct opengpu_sched_job *consumer=queued[queued_count-1];context->bindings[2]=old_texture;
    assert(source.refs==4&&source_resv.reads==1&&source_resv.last_usage==DMA_RESV_USAGE_READ);
    assert(source_resv.wait_usage==DMA_RESV_USAGE_WRITE&&!scheduler_ready(consumer));
    request.source.handle=63;request.source.offset=4092; /* Captured metadata must not move either job. */
    writer.signaled=true;assert(!scheduler_ready(first));
    for(unsigned i=0;i<8;i++)values[i]=2000+i; /* Real producer completes after enqueue; data is not snapshotted. */
    reader.signaled=true;assert(scheduler_ready(first)&&!scheduler_ready(second));
    finish(g,first,0);assert(source.refs==3&&scheduler_ready(second)&&!scheduler_ready(consumer));
    for(unsigned i=0;i<8;i++)assert(values[i]==2001+i);
    finish(g,second,-EIO);assert(source.refs==2&&writer.refs==2&&reader.refs==1&&scheduler_ready(consumer));
    for(unsigned i=0;i<8;i++)assert(values[i]==2002+i); /* An acknowledged update survives an execution fault. */
    finish(g,consumer,0);assert(source.refs==1&&writer.refs==1&&reader.refs==1);
    assert(!g->regs[OPENGPU_ATOMIC_COUNTER_COMMAND_REG_CONTROL/4]);
    for(unsigned i=0;i<8;i++)assert(values[i]==2002+i);
    source_resv.prior_write=source_resv.prior_read=NULL;
    rf->context=context;request=valid;

    /* Exercise the actual common launch selection with all resource domains.
     * Only discovered shared admission accepts the complete 512-word shader;
     * an invalid initialization never enqueues or retains any of 51 objects.
     * This fixture checks admission/ownership, not shader execution. */
    struct opengpu_resource_binding *shader_binding=context->bindings[0];
    struct drm_gem_object *shader_object=shader_binding->object;
    void *original_code=shader_object->vaddr;
    u64 original_bytes=shader_binding->size,original_object_bytes=shader_object->size;
    u32 full_code[512];struct opg_shared_layout shared_layout;
    assert(opg_shared_program(full_code,false,0xa1100000u,&shared_layout)==512);
    shader_object->vaddr=full_code;shader_binding->size=shader_object->size=sizeof(full_code);
    u32 original_caps=g->hw.capabilities,original_flags=g->hw.compute_resource_flags;
    g->hw.capabilities|=GPU_CAP_COMPUTE_SCALAR_FPU;
    g->hw.compute_resource_flags|=OPENGPU_COMPUTE_RESOURCE_WORD_ATOMICS |
        OPENGPU_COMPUTE_RESOURCE_IMAGE_ATOMICS | OPENGPU_COMPUTE_RESOURCE_STORAGE_ATOMICS;
    unsigned shared_before=queued_count;
    assert(opengpu_compute_counter_source_resources_ioctl(drm,&request,file)==-EINVAL);
    assert(queued_count==shared_before&&source.refs==1&&!buffers);
    g->hw.compute_shared_limits=(struct opengpu_compute_shared_limits){OPG_SHARED_BASE,16384,16,true};
    assert(!opengpu_compute_counter_source_resources_ioctl(drm,&request,file));
    struct opengpu_sched_job *shared_job=queued[queued_count-1];
    assert(shared_job->object_count==51&&!memcmp(shared_job->shader.cpu,full_code,sizeof(full_code)));
    opengpu_sched_free_job(&shared_job->base);assert(source.refs==1&&!buffers);
    full_code[shared_layout.barrier]=0x00000013u;shared_before=queued_count;
    assert(opengpu_compute_counter_source_resources_ioctl(drm,&request,file)==-EINVAL);
    assert(queued_count==shared_before&&source.refs==1&&!buffers);
    g->hw.compute_shared_limits=(struct opengpu_compute_shared_limits){0};
    g->hw.capabilities=original_caps;g->hw.compute_resource_flags=original_flags;
    shader_object->vaddr=original_code;shader_binding->size=original_bytes;shader_object->size=original_object_bytes;

    unsigned before=queued_count,reads=read_signals;
    for(unsigned bad=0;bad<29;bad++) {
        request=valid;struct opengpu_resource_binding *texture=context->bindings[2];
        u64 dma=source.dma_addr;struct dma_resv *resv=source.resv;
        struct drm_gem_object *handle=rf->handles[51];size_t size=source.size;
        switch(bad) {
        case 0:request.version=0;break;case 1:request.version=2;break;
        case 2:request.pad[0]=1;break;case 3:request.pad[1]=1;break;case 4:request.pad[2]=1;break;
        case 5:request.source.handle=0;break;case 6:request.source.handle=63;break;
        case 7:request.source.count=0;break;case 8:request.source.count=9;break;
        case 9:request.source.offset=2;break;case 10:request.source.offset=8192-4;break;
        case 11:request.source.offset=UINT64_MAX-3;break;
        case 12:source.import_attach=&source;break;
        case 13:source.dma_addr=0xfffff000;break;case 14:source.dma_addr++;break;case 15:source.size--;break;
        case 16:request.resources.resources.counter.count=8;break;
        case 17:request.resources.resources.resource_flags|=OPENGPU_COMPUTE_UNIFORM_RESOURCE_COUNTERS;break;
        /* Bit 3 would select a larger checked view, not an unknown flag. */
        case 18:request.resources.resources.resource_flags|=1u<<31;break;
        case 19:request.resources.version=2;break;case 20:request.resources.pad[1]=1;break;
        case 21:request.resources.blocks[0].handle=51;break;
        case 22:rf->handles[51]=texture->object;break;
        case 23:source.resv=texture->object->resv;break;
        case 24:source.dma_addr=texture->object->dma_addr-4096;request.source.offset=0;break;
        case 25:g->hw.compute_counter_transport=false;break;
        case 26:g->hw.capabilities&=~GPU_CAP_PROTECTED_VM_STATE;break;
        case 27:context->vm.enabled=false;break;
        case 28:g->hw.compute_uniform_transport=false;break;
        }
        assert(opengpu_compute_counter_source_resources_ioctl(drm,&request,file)<0);
        source.import_attach=NULL;source.dma_addr=dma;source.resv=resv;source.size=size;rf->handles[51]=handle;
        g->hw.compute_counter_transport=g->hw.compute_uniform_transport=true;g->hw.capabilities=GPU_CAP_UNIFIED_COMMANDS|GPU_CAP_PROTECTED_VM_STATE;
        context->vm.enabled=true;
        assert(queued_count==before&&read_signals==reads&&source.refs==1&&!buffers&&!rf->lock&&context->refs==1);
        for(unsigned i=2;i<15;i++)assert(rf->handles[i]->refs==1);
    }
    request=valid;
    for(unsigned n=1;n<=6;n++) {
        fail_allocation=allocation+n;
        assert(opengpu_compute_counter_source_resources_ioctl(drm,&request,file)==-ENOMEM);
        fail_allocation=0;assert(queued_count==before&&source.refs==1&&!buffers);
    }
    for(unsigned n=1;n<=7;n++) {
        fail_heap=heap_allocation+n;
        assert(opengpu_compute_counter_source_resources_ioctl(drm,&request,file)==-ENOMEM);
        fail_heap=0;assert(queued_count==before&&source.refs==1&&!buffers);
    }
    dep_error=-EIO;
    assert(opengpu_compute_counter_source_resources_ioctl(drm,&request,file)==-EIO);
    dep_error=0;assert(queued_count==before&&source.refs==1&&!buffers);
    assert(!opengpu_compute_counter_source_resources_ioctl(drm,&request,file));
    struct opengpu_sched_job *cancelled=queued[queued_count-1];unsigned maps=mapping;
    opengpu_sched_free_job(&cancelled->base);
    assert(mapping==maps&&source.refs==1&&!buffers); /* Cancel before run never maps data. */
    for(unsigned n=1;n<=6;n++) {
        assert(!opengpu_compute_counter_source_resources_ioctl(drm,&request,file));
        struct opengpu_sched_job *failed=queued[queued_count-1];fail_map_at=mapping+n;
        assert(opengpu_job_run(failed)==ERR_PTR(-ENOMEM));fail_map_at=0;
        opengpu_sched_free_job(&failed->base);assert(source.refs==1&&!buffers);
    }
    assert(!opengpu_compute_counter_source_resources_ioctl(drm,&request,file));
    struct opengpu_sched_job *failed=queued[queued_count-1];invalidate_error=-EIO;
    assert(opengpu_job_run(failed)==ERR_PTR(-EIO));invalidate_error=0;
    opengpu_sched_free_job(&failed->base);assert(source.refs==1&&!buffers);

    /* GUM1 is unnecessary for the source-only profile. Retain exact nested
     * versions/zeros/flags and admit real counter opcodes through that profile. */
    u32 saved[32];struct drm_gem_object *shader=context->bindings[0]->object;
    assert(shader->size==sizeof(saved));memcpy(saved,shader->vaddr,sizeof(saved));
    memset(shader->vaddr,0,sizeof(saved));u32 *code=shader->vaddr;
    code[0]=0xc100f057u;code[1]=0x5e003157u;code[2]=0x4a01032bu;code[3]=OPENGPU_SHADER_CEASE;
    request=valid;request.resources.active_mask=0;
    memset(request.resources.blocks,0,sizeof(request.resources.blocks));memset(&request.resources.defaults,0,sizeof(request.resources.defaults));
    g->hw.compute_uniform_transport=false;
    for(unsigned bad=0;bad<7;bad++) {
        struct drm_opengpu_compute_counter_source_resources wrong=request;
        switch(bad) {
        case 0:wrong.resources.blocks[0].handle=2;break;case 1:wrong.resources.defaults.bytes=4;break;
        case 2:wrong.resources.version=0;break;case 3:wrong.resources.pad[0]=1;break;
        case 4:wrong.resources.resources.resource_flags|=1u<<31;break;
        case 5:wrong.resources.resources.counter.slot=38;break;
        case 6:wrong.resources.resources.resource_flags&=~OPENGPU_COMPUTE_COUNTER_RESOURCE_IMAGES;break;
        }
        assert(opengpu_compute_counter_source_resources_ioctl(drm,&wrong,file)==-EINVAL&&source.refs==1&&!buffers);
    }
    assert(!opengpu_compute_counter_source_resources_ioctl(drm,&request,file));
    struct opengpu_sched_job *bare=queued[queued_count-1];assert(!bare->kernel.uniform_enabled&&bare->object_count==38);
    finish(g,bare,0);assert(source.refs==1&&!buffers);
    request.source.offset=8192-4;request.source.count=1;
    assert(!opengpu_compute_counter_source_resources_ioctl(drm,&request,file));
    finish(g,queued[queued_count-1],0);assert(((u32 *)source.vaddr)[2047]==1&&source.refs==1);
    g->hw.compute_uniform_transport=true;memcpy(shader->vaddr,saved,sizeof(saved));request=valid;

    /* Fresh original backing and root, two pages, after the old VA was revoked. */
    struct dma_resv fresh_resv={0};u32 fresh_data[2048]={0};
    struct drm_gem_object fresh={.resv=&fresh_resv,.dma_addr=0x61000000,.size=8192,.refs=1,.vaddr=fresh_data};
    rf->handles[51]=&fresh;request.source.offset=4092;
    alternate.vm.root=0x80000aaa;request.resources.resources.launch.context_id=2;rf->context=&alternate;
    assert(!opengpu_compute_counter_source_resources_ioctl(drm,&request,file));
    struct opengpu_sched_job *reused=queued[queued_count-1];
    assert(reused->counter_source.object==&fresh&&reused->counter_source.va==0xb1c00ffc);
    finish(g,reused,0);assert(fresh.refs==1&&alternate.refs==1&&source.refs==1);
    for(unsigned i=0;i<ARRAY_SIZE(fresh_data);i++)assert(fresh_data[i]==(u32)(i>=1023&&i<1031));
    rf->context=context;rf->handles[51]=&source;request=valid;

    assert(!opengpu_compute_counter_source_resources_ioctl(drm,&request,file));
    struct opengpu_sched_job *q=queued[queued_count-1];unmap_error=-EIO;
    finish(g,q,0);assert(g->hw.wedged&&source.refs==2&&q->counter_source.object==&source&&q->temporary_mapping_count==7);
    /* An explicit external reset is the only simulated reclamation of a
     * quarantined job. The borrowed GEM must never pass through buffer_free. */
    unmap_error=0;
    for(unsigned i=0;i<q->temporary_mapping_count;i++)assert(!opengpu_mmu_vm_unmap(g,&context->vm,q->temporary_mappings[i].va,q->temporary_mappings[i].size));
    for(unsigned i=0;i<q->object_count;i++)drm_gem_object_put(q->objects[i]);
    free(q->objects);
    opengpu_buffer_free(g,&q->shader);opengpu_buffer_free(g,&q->texture_records);opengpu_buffer_free(g,&q->storage_records);
    opengpu_buffer_free(g,&q->image_records);opengpu_buffer_free(g,&q->counter_records);opengpu_buffer_free(g,&q->uniform_snapshot);
    opengpu_context_put(q->context);free(q);g->hw.wedged=false;
    assert(source.refs==1&&!buffers&&context->refs==1);
    for(unsigned i=0;i<vm_map_count;i++)assert(!vm_maps[i].live);
    indirect_cases(drm,file,context,valid);
    indirect_v2_cases(drm,file,context,valid);
    release_fence(&source_resv.last);release_fence(&fresh_resv.last);release_fence(&alternate.last_fence);
    free(source.vaddr);rf->handles[51]=NULL;
    puts("independent counter source: all12UB/defaults/32textures/4images/4x128MiB SSBOs +8counters, 51refs/52locks, original-GEM WRITE ownership/two roots/2pages/fault/cancel/quarantine/reuse PASS (mock kernel/MMIO; no GPU execution)");
}

int main(void)
{
    u32 code[32]={(7u<<25)|(5u<<7)|0x0bu,0x0050a023u,0xc1087057u,
        0x5e003157u,(7u<<26)|(1u<<25)|(2u<<20)|(2u<<15)|(3u<<7)|0x2bu,OPENGPU_SHADER_CEASE};
    struct dma_resv resv[51]={0};struct drm_gem_object objects[51]={0};
    struct opengpu_resource_binding shader={.object=&objects[0],.dma=0x40000,.size=sizeof(code),.type=OPENGPU_RESOURCE_COMPUTE_SHADER};
    struct opengpu_resource_binding kernarg={.object=&objects[1],.dma=0x50000,.va=0x80000000,.size=4096,.type=OPENGPU_RESOURCE_COMPUTE_KERNARG};
    struct opengpu_render_context context={.vm={.enabled=true,.root=0x80000111,.owner_cookie=71},.id=1,.refs=1};
    struct opengpu_render_context second_context={.vm={.enabled=true,.root=0x80000222,.owner_cookie=72},.id=2,.refs=1};
    struct opengpu_file rf={.context=&context};struct drm_file file={.driver_priv=&rf};
    struct opengpu_device gpu={.hw={.capabilities=GPU_CAP_UNIFIED_COMMANDS|GPU_CAP_PROTECTED_VM_STATE,
        .compute_uniform_transport=true,.compute_local_limits={128,128,true}}};
    struct drm_device drm={.dev=&gpu};
    wait_device=&gpu;
    struct drm_opengpu_compute_uniform_resources request={.version=1,.active_mask=0xfff,
        .resources.launch={.context_id=1,.shader_slot=1,.kernarg_slot=2,.grid={2,1,1},.local={128,1,1},.in_syncobj=1,.out_syncobj=2}};
    struct dma_fence input={.refs=1};input_sync.fence=&input;
    for(unsigned i=0;i<ARRAY_SIZE(objects);i++)objects[i]=(struct drm_gem_object){.resv=&resv[i],.refs=1,.dma_addr=0x40000+i*0x40000};
    objects[0].vaddr=code;objects[0].size=sizeof(code);objects[0].dma_addr=shader.dma;
    objects[1].size=4096;objects[1].dma_addr=kernarg.dma;
    context.bindings[0]=&shader;context.bindings[1]=&kernarg;
    second_context.bindings[0]=&shader;second_context.bindings[1]=&kernarg;
    for(unsigned i=0;i<13;i++){
        struct drm_opengpu_compute_uniform_view *v=i<12?&request.blocks[i]:&request.defaults;
        unsigned n=i+2;objects[n].size=i<12?16384:4096;objects[n].vaddr=malloc(objects[n].size);assert(objects[n].vaddr);
        for(unsigned w=0;w<objects[n].size/4;w++)((u32 *)objects[n].vaddr)[w]=0x41000000u+i*0x01000000u+w*0x9e3779b1u;
        rf.handles[n]=&objects[n];
        *v=(struct drm_opengpu_compute_uniform_view){.handle=n,.bytes=(u32)objects[n].size};
    }
    resv[2].producer=true;
    gpu.regs[GPU_REG_UCMD_STATUS/4]=GPU_UCMD_STATUS_READY;
    request.resources.launch.flags=OPENGPU_COMPUTE_BUFFER_BOUNDS |
        OPENGPU_COMMAND_WAIT_EVENT | OPENGPU_COMMAND_SIGNAL_EVENT;
    request.resources.launch.wait_event=0x1234;
    request.resources.launch.signal_event=0x4567;
    assert(opengpu_compute_uniform_resources_ioctl(&drm,&request,&file)==-EOPNOTSUPP);
    assert(!queued_count&&!buffers&&!gpu.kicks&&!gpu.uniform_writes&&context.refs==1);
    assert(!input_gets&&!input_waits&&!input_puts);
    gpu.hw.compute_storage_transport=gpu.hw.compute_counter_transport=true;
    gpu.hw.compute_resource_flags=bounds_features;
    assert(opengpu_compute_uniform_resources_ioctl(&drm,&request,&file)==0&&queued_count==1);
    struct opengpu_sched_job *first=queued[0];
    assert(first->kernel.buffer_bounds);
    request.resources.launch.flags=request.resources.launch.wait_event=request.resources.launch.signal_event=0;
    assert(first->object_count==14&&context.refs==2&&input_gets==1&&input_waits==1&&input_puts==1);
    assert(first->uniform_snapshot.size==204800&&word(first->uniform_snapshot.cpu,0)==OPENGPU_UNIFORM_ROOT_MAGIC);
    assert(word(first->uniform_snapshot.cpu,3)==1&&first->kernel.uniform.context==1);
    assert(word(first->uniform_snapshot.cpu,6)==2&&word(first->uniform_snapshot.cpu,7)==0xfff);
    assert(first->kernel.uniform.root==0xb1800000&&first->kernel.uniform.private_base==kernarg.va);
    for(unsigned i=0;i<13;i++){
        const void *record=(u8 *)first->uniform_snapshot.cpu+(i<12?64+i*64:1600);
        u32 base=word(record,8),offset=base-first->kernel.uniform.root;
        assert(offset==4096+i*16384&&word(record,0)==OPENGPU_UNIFORM_BINDING_MAGIC&&word(record,1)==64&&word(record,2)==1);
        assert(word(record,3)==1&&word(record,6)==(i<12?i:31)&&word(record,7)==4&&word(record,14)==1);
        assert(word(record,9)==base+objects[i+2].size&&!word(record,10));
        assert(word(record,11)==base&&word(record,12)==base+objects[i+2].size&&!word(record,13));
        assert(!memcmp((u8 *)first->uniform_snapshot.cpu+offset,objects[i+2].vaddr,objects[i+2].size));
        assert(resv[i+2].waits==1&&resv[i+2].reads==1&&objects[i+2].refs==2&&!resv[i+2].locked);
        memset(objects[i+2].vaddr,0x73,objects[i+2].size);
    }
    assert(((u8 *)first->uniform_snapshot.cpu)[4096]==0xa5);
    request.blocks[0].offset=UINT64_MAX; /* Poison the caller after successful capture. */
    assert(first->uniform_snapshot.size==204800&&((u8 *)first->uniform_snapshot.cpu)[4096]==0xa5);
    request.blocks[0].offset=0;
    request.resources.launch.context_id=2;rf.context=&second_context;
    assert(opengpu_compute_uniform_resources_ioctl(&drm,&request,&file)==0&&queued_count==2&&context.refs==2&&second_context.refs==2);
    assert(queued[1]->uniform_snapshot.cpu!=first->uniform_snapshot.cpu&&((u8 *)queued[1]->uniform_snapshot.cpu)[4096]==0x73);
    assert(word(queued[1]->uniform_snapshot.cpu,3)==2&&queued[1]->kernel.uniform.context==2);
    assert(!queued[1]->kernel.buffer_bounds);
    finish(&gpu,first,0);
    assert(gpu.kicks==1&&gpu.pops==1&&gpu.captured[0]==0x501&&gpu.captured[1]==0xb1800000&&context.refs==1);
    assert(gpu.regs[GPU_REG_UCMD_FLAGS/4]==(GPU_UCMD_FLAG_WAIT_EVENT|GPU_UCMD_FLAG_SIGNAL_EVENT));
    assert(gpu.regs[GPU_REG_UCMD_WAIT_EVENT/4]==0x1234&&gpu.regs[GPU_REG_UCMD_SIGNAL_EVENT/4]==0x4567);
    finish(&gpu,queued[1],-EIO);
    assert(gpu.kicks==2&&gpu.pops==2&&context.refs==1&&second_context.refs==1&&!buffers&&unmaps==4);
    assert(gpu.captured[0]==0x101&&!gpu.regs[GPU_REG_UCMD_FLAGS/4]&&
           !gpu.regs[GPU_REG_UCMD_WAIT_EVENT/4]&&!gpu.regs[GPU_REG_UCMD_SIGNAL_EVENT/4]);
    gpu.hw.compute_storage_transport=gpu.hw.compute_counter_transport=false;
    gpu.hw.compute_resource_flags=0;
    request.resources.launch.context_id=1;rf.context=&context;
    for(unsigned i=2;i<15;i++)assert(objects[i].refs==1&&!resv[i].locked);

    /* Reachable maximum: 13 distinct uniform GEMs + 32 distinct textures +
     * four 128MiB SSBOs, with all four images sharing those storage backings.
     * No permanent binding slot is invented for a fifth counter backing. */
    struct drm_opengpu_compute_texture_view texture_views[32]={0};
    struct opengpu_resource_binding resource_bindings[36]={0};
    struct drm_opengpu_compute_uniform_resources uniform_only=request;
    for(unsigned i=2;i<15;i++)for(unsigned w=0;w<objects[i].size/4;w++)
        ((u32 *)objects[i].vaddr)[w]=0x53000000u+i*0x01000000u+w*0x9e3779b1u;
    gpu.hw.compute_texture_transport=gpu.hw.compute_storage_transport=gpu.hw.compute_image_transport=gpu.hw.compute_counter_transport=true;
    for(unsigned i=0;i<32;i++) {
        unsigned object=i+15,slot=i+3;
        objects[object].size=4096;objects[object].dma_addr=0x02000000+i*0x400000ULL;
        resource_bindings[i]=(struct opengpu_resource_binding){.object=&objects[object],
            .dma=objects[object].dma_addr,.va=0xa0000000ULL+slot*0x400000ULL,.size=4096,.type=OPENGPU_RESOURCE_COMPUTE_TEXTURE};
        struct opengpu_kernarg_va_plan plan;
        assert(!opengpu_texture_va_plan(resource_bindings[i].dma,resource_bindings[i].size,slot,4096,&plan)&&plan.va==resource_bindings[i].va);
        context.bindings[slot-1]=&resource_bindings[i];
        texture_views[i]=(struct drm_opengpu_compute_texture_view){.slot=slot,.format=3,
            .width=4,.height=4,.depth=1,.layers=1,.level_count=1};
        texture_views[i].levels[0]=(struct drm_opengpu_compute_texture_level){
            .width=4,.height=4,.depth=1,.layers=1,.row_pitch=16,.block_bytes=4};
    }
    for(unsigned i=0;i<4;i++) {
        unsigned object=i+47,slot=i+35;
        objects[object].size=0x08000000;objects[object].dma_addr=0x30000000+i*0x08000000ULL;
        resource_bindings[i+32]=(struct opengpu_resource_binding){.object=&objects[object],
            .dma=objects[object].dma_addr,.va=OPENGPU_STORAGE_VA_BASE+i*OPENGPU_STORAGE_VA_STRIDE,.size=0x08000000,.type=OPENGPU_RESOURCE_COMPUTE_STORAGE};
        struct opengpu_kernarg_va_plan plan;
        assert(!opengpu_storage_va_plan(resource_bindings[i+32].dma,resource_bindings[i+32].size,i,4096,&plan)&&plan.va==resource_bindings[i+32].va);
        context.bindings[slot-1]=&resource_bindings[i+32];
        request.resources.bindings[i]=(struct drm_opengpu_compute_storage_binding){slot,3};
        request.resources.images[i]=(struct drm_opengpu_compute_image_view){.slot=slot,
            .flags=OPENGPU_COMPUTE_IMAGE_READ|OPENGPU_COMPUTE_IMAGE_WRITE,
            .storage_format=OPENGPU_TEXTURE_FORMAT_R32UI,.image_format=OPENGPU_TEXTURE_FORMAT_R32UI,
            .width=4,.height=4,.depth=1,.layers=1,.row_pitch=16};
    }
    request.resources.textures=(uintptr_t)texture_views;request.resources.texture_count=32;
    request.resources.resource_flags=OPENGPU_COMPUTE_COUNTER_RESOURCE_STORAGE|OPENGPU_COMPUTE_COUNTER_RESOURCE_IMAGES;
    struct drm_opengpu_compute_counter_resources all_backings=request.resources;
    assert(!opengpu_compute_uniform_resources_ioctl(&drm,&request,&file));
    struct opengpu_sched_job *maximum=queued[queued_count-1];
    assert(maximum->object_count==50&&peak_locks==51&&maximum->uniform_snapshot.size==204800);
    for(unsigned i=0;i<13;i++)assert(!memcmp((u8 *)maximum->uniform_snapshot.cpu+4096+i*16384,objects[i+2].vaddr,objects[i+2].size));
    for(unsigned i=12*64+64;i<24*64+64;i++)assert(!((u8 *)maximum->uniform_snapshot.cpu)[i]);
    for(unsigned i=0;i<maximum->object_count;i++)for(unsigned j=0;j<i;j++)assert(maximum->objects[i]!=maximum->objects[j]);
    for(unsigned i=2;i<15;i++)assert(objects[i].refs==2&&resv[i].last==&maximum->base.s_fence->finished);
    for(unsigned i=15;i<47;i++)assert(objects[i].refs==2&&resv[i].reads==1&&!resv[i].writes);
    for(unsigned i=47;i<51;i++)assert(objects[i].refs==2&&resv[i].writes==1&&!resv[i].reads);
    for(unsigned i=0;i<4;i++)assert(word((u8 *)maximum->storage_records.cpu+i*64,11)==
        resource_bindings[i+32].va+resource_bindings[i+32].size);
    finish(&gpu,maximum,0);assert(!buffers);

    /* Distinct reservations cannot synchronize overlapping allocations, even
     * when this job only reads the texture and snapshots its uniform source. */
    u64 texture_dma=objects[15].dma_addr;unsigned overlap_queued=queued_count;
    objects[15].dma_addr=resource_bindings[0].dma=objects[2].dma_addr;
    int overlap_result=opengpu_compute_uniform_resources_ioctl(&drm,&request,&file);
    if(overlap_result!=-EINVAL)fprintf(stderr,"different-BO READ texture/uniform DMA overlap admitted: ret=%d queued=%u\n",overlap_result,queued_count-overlap_queued);
    assert(overlap_result==-EINVAL&&queued_count==overlap_queued&&!buffers);
    objects[15].dma_addr=resource_bindings[0].dma=texture_dma;

    /* A uniform and a read-only texture of the same BO retain exactly one
     * strongest READ dependency, despite thirteen separate uniform views. */
    struct opengpu_resource_binding original_texture=resource_bindings[0];
    resource_bindings[0].object=&objects[2];resource_bindings[0].dma=objects[2].dma_addr;
    resource_bindings[0].size=objects[2].size;
    unsigned alias_waits=resv[2].waits,alias_reads=resv[2].reads;
    assert(!opengpu_compute_uniform_resources_ioctl(&drm,&request,&file));
    struct opengpu_sched_job *read_alias=queued[queued_count-1];
    assert(read_alias->object_count==49&&objects[2].refs==2&&resv[2].waits==alias_waits+1&&resv[2].reads==alias_reads+1);
    finish(&gpu,read_alias,0);resource_bindings[0]=original_texture;

    counter_source_cases(&drm,&file,&context,request);
    request.resources.counter=(struct drm_opengpu_compute_counter_binding){.slot=38,.count=8};
    request.resources.resource_flags|=OPENGPU_COMPUTE_UNIFORM_RESOURCE_COUNTERS;
    unsigned before=queued_count;
    assert(opengpu_compute_uniform_resources_ioctl(&drm,&request,&file)==-EINVAL&&queued_count==before&&!buffers);
    /* Existing Linux counter transport has four total storage windows: only
     * three distinct SSBOs coexist with its required disjoint counter view. */
    request.resources.bindings[3]=(struct drm_opengpu_compute_storage_binding){0};
    request.resources.images[3]=request.resources.images[2];
    assert(!opengpu_compute_uniform_resources_ioctl(&drm,&request,&file));
    struct opengpu_sched_job *counter_job=queued[queued_count-1];
    assert(counter_job->object_count==50&&counter_job->kernel.counter_enabled&&counter_job->counter_records.size==64);
    assert(word(counter_job->counter_records.cpu,11)-word(counter_job->counter_records.cpu,10)==32);
    finish(&gpu,counter_job,0);assert(!buffers);
    request=uniform_only;
    request.active_mask=0;memset(request.blocks,0,sizeof(request.blocks));
    assert(!opengpu_compute_uniform_resources_ioctl(&drm,&request,&file));
    struct opengpu_sched_job *defaults_only=queued[queued_count-1];
    assert(defaults_only->uniform_snapshot.size==8192&&defaults_only->object_count==2);
    assert(!word(defaults_only->uniform_snapshot.cpu,7)&&!word(defaults_only->uniform_snapshot.cpu,10)&&word(defaults_only->uniform_snapshot.cpu,14)==1);
    assert(!memcmp((u8 *)defaults_only->uniform_snapshot.cpu+4096,objects[14].vaddr,4096));
    finish(&gpu,defaults_only,0);request=uniform_only;
    unsigned healthy_kicks=gpu.kicks;

    /* Same-BO multiple ranges are independent copies with one read fence/ref. */
    request.active_mask=3;memset(request.blocks,0,sizeof(request.blocks));request.defaults=(struct drm_opengpu_compute_uniform_view){0};
    request.blocks[0]=(struct drm_opengpu_compute_uniform_view){.handle=2,.bytes=64,.offset=0};
    request.blocks[1]=(struct drm_opengpu_compute_uniform_view){.handle=2,.bytes=64,.offset=32};
    unsigned reads=resv[2].reads,waits=resv[2].waits;before=queued_count;
    assert(!opengpu_compute_uniform_resources_ioctl(&drm,&request,&file)&&queued_count==before+1);
    struct opengpu_sched_job *same=queued[before];assert(same->object_count==2&&objects[2].refs==2);
    assert(!memcmp((u8 *)same->uniform_snapshot.cpu+4096,objects[2].vaddr,64));
    assert(!memcmp((u8 *)same->uniform_snapshot.cpu+4352,(u8 *)objects[2].vaddr+32,64));
    assert(resv[2].reads==reads+1&&resv[2].waits==waits+1);
    same->base.s_fence->finished.signaled=true; /* Scheduler cancellation before run. */
    same->base.s_fence->finished.error=-ECANCELED;opengpu_sched_free_job(&same->base);
    assert(objects[2].refs==1&&!buffers&&context.refs==1&&gpu.kicks==healthy_kicks);
    /* Different objects must have disjoint complete allocations, even if the
     * selected read-only subranges themselves happen not to overlap. */
    u64 second_source_dma=objects[3].dma_addr;
    objects[3].dma_addr=objects[2].dma_addr;request.blocks[1].handle=3;request.blocks[1].offset=8192;
    before=queued_count;
    assert(opengpu_compute_uniform_resources_ioctl(&drm,&request,&file)==-EINVAL&&queued_count==before&&!buffers&&objects[2].refs==1&&objects[3].refs==1);
    objects[3].dma_addr=second_source_dma;

    /* The metadata/fence/source errors never enqueue or publish a read fence. */
    request.active_mask=1;request.blocks[1]=(struct drm_opengpu_compute_uniform_view){0};
    const struct drm_opengpu_compute_uniform_resources valid=request;
    void *source0=objects[2].vaddr;u64 source0_dma=objects[2].dma_addr;
    for(unsigned which=0;which<38;which++){
        request=valid;before=queued_count;reads=read_signals;
        switch(which){
        case 0:request.version=2;break;case 1:request.pad[1]=1;break;
        case 2:request.active_mask=0x1000;break;case 3:request.blocks[1]=request.blocks[0];break;
        case 4:request.blocks[0].bytes=16388;break;case 5:request.blocks[0].bytes=0;break;
        case 6:request.blocks[0].offset=UINT64_MAX-3;break;case 7:request.blocks[0].offset=16384;break;
        case 8:request.blocks[0].offset=1;break;case 9:request.blocks[0].handle=63;break;
        case 10:request.defaults=(struct drm_opengpu_compute_uniform_view){.handle=2,.bytes=4100};break;
        case 11:request.resources.resource_flags=OPENGPU_COMPUTE_RESOURCE_CHECKED_TEXTURE_VIEWS;break;
        case 12:request.resources.launch.flags=1u<<31;break;
        case 13:request.resources.launch.in_syncobj=63;break;case 14:input.error=-EIO;break;
        case 15:wait_error=-ETIMEDOUT;break;case 16:gpu.hw.compute_uniform_transport=false;break;
        case 17:objects[2].import_attach=&objects[2];break;case 18:objects[2].resv=objects[1].resv;break;
        case 19:gpu.hw.capabilities=GPU_CAP_UNIFIED_COMMANDS;break;
        case 20:gpu.hw.capabilities=GPU_CAP_PROTECTED_VM_STATE;break;
        case 21:context.vm.enabled=false;break;case 22:objects[2].vaddr=NULL;break;
        case 23:objects[2].dma_addr=UINT64_MAX-3;break;case 24:objects[2].dma_addr=shader.dma;break;
        case 25:objects[2].dma_addr=kernarg.dma;break;case 26:request.blocks[0].bytes=3;break;
        case 27:request.blocks[0].handle=0;break;case 28:request.resources.launch.out_syncobj=63;break;
        case 29:request.resources.counter=(struct drm_opengpu_compute_counter_binding){.slot=38,.count=8};break;
        case 30:request.resources.bindings[0]=(struct drm_opengpu_compute_storage_binding){35,1};break;
        case 31:request.resources.images[0].slot=35;break;
        case 32:request.resources.textures=(uintptr_t)texture_views;break;
        case 33:request.resources.texture_count=33;request.resources.textures=(uintptr_t)texture_views;break;
        case 34:request.defaults.bytes=4;break;case 35:request.active_mask=0;break;
        case 36:request.resources.launch.context_id=63;break;
        case 37:request.resources.texture_count=1;request.resources.textures=(uintptr_t)texture_views;copy_error=1;break;
        }
        assert(opengpu_compute_uniform_resources_ioctl(&drm,&request,&file)<0&&queued_count==before&&read_signals==reads);
        input.error=0;wait_error=0;gpu.hw.compute_uniform_transport=true;objects[2].import_attach=NULL;objects[2].resv=&resv[2];
        gpu.hw.capabilities=GPU_CAP_UNIFIED_COMMANDS|GPU_CAP_PROTECTED_VM_STATE;context.vm.enabled=true;
        objects[2].vaddr=source0;objects[2].dma_addr=source0_dma;copy_error=0;
        assert(objects[2].refs==1&&!buffers&&context.refs==1&&!rf.lock);
    }
    request=valid;
    fail_wait_object=&objects[2];before=queued_count;reads=read_signals;
    assert(opengpu_compute_uniform_resources_ioctl(&drm,&request,&file)==-EIO&&queued_count==before&&read_signals==reads&&!buffers&&objects[2].refs==1);
    fail_wait_object=NULL;
    request=uniform_only;request.blocks[8].handle=63;
    assert(opengpu_compute_uniform_resources_ioctl(&drm,&request,&file)==-ENOENT&&queued_count==before&&read_signals==reads&&!buffers);
    for(unsigned i=2;i<15;i++)assert(objects[i].refs==1);
    request=valid;
    for(unsigned fail=1;fail<=2;fail++){
        fail_allocation=allocation+fail;before=queued_count;
        assert(opengpu_compute_uniform_resources_ioctl(&drm,&request,&file)==-ENOMEM&&queued_count==before&&!buffers&&objects[2].refs==1);
        fail_allocation=0;
    }
    dep_error=-EIO;before=queued_count;
    assert(opengpu_compute_uniform_resources_ioctl(&drm,&request,&file)==-EIO&&queued_count==before&&!buffers&&objects[2].refs==1);
    dep_error=0;
    for(unsigned fail=1;fail<=3;fail++){
        fail_heap=heap_allocation+fail;before=queued_count;
        assert(opengpu_compute_uniform_resources_ioctl(&drm,&request,&file)==-ENOMEM&&queued_count==before&&!buffers&&objects[2].refs==1);
        fail_heap=0;
    }
    assert(!opengpu_compute_uniform_resources_ioctl(&drm,&request,&file));
    struct opengpu_sched_job *badmap=queued[queued_count-1];map_error=-ENOMEM;
    assert(opengpu_job_run(badmap)==ERR_PTR(-ENOMEM)&&gpu.kicks==healthy_kicks);map_error=0;
    opengpu_sched_free_job(&badmap->base);assert(!buffers&&objects[2].refs==1);
    /* Fail specifically at the uniform snapshot map, after earlier mappings
     * succeeded. Retirement must revoke those mappings without a SUBMIT. */
    assert(!opengpu_compute_uniform_resources_ioctl(&drm,&request,&file));
    struct opengpu_sched_job *badsnapshot=queued[queued_count-1];snapshot_map_error=-ENOMEM;
    assert(opengpu_job_run(badsnapshot)==ERR_PTR(-ENOMEM)&&gpu.kicks==healthy_kicks);
    snapshot_map_error=0;opengpu_sched_free_job(&badsnapshot->base);
    assert(!buffers&&objects[2].refs==1&&context.refs==1);
    for(unsigned i=0;i<vm_map_count;i++)assert(!vm_maps[i].live);
    assert(!opengpu_compute_uniform_resources_ioctl(&drm,&request,&file));
    struct opengpu_sched_job *badpublish=queued[queued_count-1];invalidate_error=-EIO;
    assert(opengpu_job_run(badpublish)==ERR_PTR(-EIO)&&gpu.kicks==healthy_kicks);invalidate_error=0;
    opengpu_sched_free_job(&badpublish->base);assert(!buffers&&objects[2].refs==1);
    assert(!opengpu_compute_uniform_resources_ioctl(&drm,&request,&file));
    finish(&gpu,queued[queued_count-1],0);assert(gpu.kicks==healthy_kicks+1&&gpu.pops==gpu.kicks&&!buffers&&objects[2].refs==1);
    /* Failed revocation quarantines the snapshot, every source and context.
     * Only an explicitly simulated external reset permits fixture reclamation. */
    assert(!opengpu_compute_uniform_resources_ioctl(&drm,&request,&file));
    struct opengpu_sched_job *quarantine=queued[queued_count-1];unmap_error=-EIO;
    finish(&gpu,quarantine,0);
    assert(gpu.hw.wedged&&buffers==2&&objects[2].refs==2&&context.refs==2&&quarantine->uniform_snapshot.cpu);
    unmap_error=0;
    for(unsigned i=0;i<quarantine->temporary_mapping_count;i++)
        assert(!opengpu_mmu_vm_unmap(&gpu,&context.vm,quarantine->temporary_mappings[i].va,quarantine->temporary_mappings[i].size));
    for(unsigned i=0;i<quarantine->object_count;i++)drm_gem_object_put(quarantine->objects[i]);
    free(quarantine->objects);opengpu_buffer_free(&gpu,&quarantine->shader);opengpu_buffer_free(&gpu,&quarantine->uniform_snapshot);
    opengpu_context_put(&context);free(quarantine);gpu.hw.wedged=false;
    assert(!buffers&&objects[2].refs==1&&context.refs==1);
    independent_image_backings(&drm,&file,&context,all_backings);
    for(unsigned i=0;i<ARRAY_SIZE(resv);i++){assert(!resv[i].locked);release_fence(&resv[i].last);}
    release_fence(&context.last_fence);release_fence(&second_context.last_fence);release_fence(&output_sync.fence);
    assert(input.refs==1&&context.refs==1);
    for(unsigned i=2;i<15;i++){assert(objects[i].refs==1);free(objects[i].vaddr);}
    puts("compute uniform flow: 12x16KiB+1024 defaults, 32textures/4images/4x128MiB SSBOs, 50refs/51locks, producer/read-fence dedup, two roots/queued snapshots, held POP/fault/cancel/quarantine/reuse PASS (mock kernel/MMIO; no GPU execution)");
    return 0;
}
