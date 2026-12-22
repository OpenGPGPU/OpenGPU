/* Actual Linux submit/scheduler/opaque owner/MMU composition. Only OS primitives
 * and the final hardware kick are modeled here; this is not GPU execution. */
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "opengpu_native_submit_fixture.h"
#include "../gpu_abi.h"
typedef uint32_t u32;
typedef uint64_t u64;
typedef unsigned char u8;
typedef unsigned spinlock_t;
struct dma_fence;
struct dma_fence_ops {const char *(*get_driver_name)(struct dma_fence *);const char *(*get_timeline_name)(struct dma_fence *);void (*release)(struct dma_fence *);};
struct dma_fence {u64 context,seqno;unsigned refs;int error;bool signaled;const struct dma_fence_ops *ops;};
struct fixture_dependency {struct fixture_dependency *next;struct dma_fence *fence;};
struct drm_sched_entity {int unused;};
struct drm_sched_fence {struct dma_fence finished;};
struct drm_sched_job {struct drm_sched_fence *s_fence;struct drm_sched_job *next;struct fixture_dependency *dependencies;};
struct opengpu_device;
static void native_fixture_progress(struct opengpu_device *);
#define OPENGPU_PRIVATE_SNAPSHOT_PROGRESS(gpu) native_fixture_progress(gpu)
#define OPENGPU_PRIVATE_SNAPSHOT_CONTEXT_EXTRA struct drm_sched_entity entity;struct dma_fence *last_fence; \
    struct opengpu_joint_feedback_object *feedback_objects;
#define OPENGPU_PRIVATE_SNAPSHOT_TEST_MAIN native_owner_component_regression
#ifdef OPENGPU_NATIVE_MMIO
#define OPENGPU_NATIVE_MMIO_DECLARE
#include "opengpu_native_mmio_fixture.inc"
#undef OPENGPU_NATIVE_MMIO_DECLARE
#endif
#include "opengpu_private_snapshot_test.c"
#undef OPENGPU_PRIVATE_SNAPSHOT_TEST_MAIN
#include "../opengpu_native_frame.h"
#include "../opengpu_native_sources_features.h"
#include "../opengpu_native_geometry_transport_features.h"
#include "../opengpu_native_sample_transport_features.h"
#include "../opengpu_tessellation_joint_host.h"
#include "../opengpu_native_advanced_blend_features.h"
#ifdef OPENGPU_NATIVE_MMIO
#include "../opengpu_compute_features.h"
#include "../opengpu_native_preflight_features.h"
#endif
#include "../opengpu_native_layout.h"
#include "../opengpu_native_frame_snapshot.c"
#include "../opengpu_native_program_snapshot.c"
#include "../opengpu_geometry_uniform_snapshot.c"
#include "../opengpu_geometry_program_snapshot.c"
#include "../opengpu_geometry_snapshot.c"
#include "../opengpu_native_layered_snapshot.c"
#include "../opengpu_native_input_snapshot.c"
#include "../opengpu_native_graph_alias.c"
#define identity native_graph_identity
#include "../opengpu_native_job_snapshot.c"
#undef identity
#include "../opengpu_tessellation_uniform_snapshot.c"
#include "../opengpu_tessellation_shader_validator.c"
#include "../opengpu_tessellation_program_snapshot.c"
#ifndef OPENGPU_PROTECTED_TESS_SOURCE
#define OPENGPU_PROTECTED_TESS_SOURCE "../opengpu_protected_tessellation.c"
#endif
#include OPENGPU_PROTECTED_TESS_SOURCE
#include "../opengpu_protected_tessellation_submit.h"
#include "../opengpu_tessellation_vertex_source.c"
#include "../opengpu_tessellation_vertex_plan.c"
#include "../opengpu_protected_tessellation_joint.c"
#include "../opengpu_six_stage_texture_snapshot.c"
#include "../opengpu_protected_tessellation_joint_geometry.c"
#define DMA_RESV_USAGE_READ 1
#define DMA_RESV_USAGE_WRITE 2
#define DRM_EXEC_INTERRUPTIBLE_WAIT 1
#define DRM_EXEC_IGNORE_DUPLICATES 2
#define lower_32_bits(v) ((u32)(v))
#define spin_lock_irqsave(p,f) do {(f)=0;assert(!*(p));*(p)=1;}while(0)
#define spin_unlock_irqrestore(p,f) do {(void)(f);assert(*(p));*(p)=0;}while(0)
#define dev_err(...) ((void)0)
#define spin_lock_init(p) (*(p)=0)
#define time_after_eq(a,b) ((long)((a)-(b))>=0)
#define atomic64_set(p,v) (*(p)=(v))
#define atomic64_read(p) (*(p))
#define atomic64_inc(p) (++*(p))
#define atomic64_dec(p) (--*(p))
#define u64_to_user_ptr(v) ((void *)(uintptr_t)(v))
#define container_of(p,t,m) ((t *)((char *)(p)-offsetof(t,m)))
struct drm_gem_object;
struct dma_resv {bool locked;struct dma_fence *read,*write;};
struct drm_gem_object {struct dma_resv *resv;size_t size;void *import_attach;};
struct drm_gem_dma_object {struct drm_gem_object base;void *vaddr;u64 dma_addr;};
struct native_original {struct native_original *next;struct drm_gem_dma_object gem;
    struct dma_resv resv;struct opengpu_buffer backing;u32 handle;unsigned refs;bool visible;};
struct opengpu_file {struct mutex lock;struct native_kernel_session *session;struct opengpu_device *gpu;};
struct drm_file {struct opengpu_file *driver_priv;u64 client_id;};
struct drm_device {struct opengpu_device *dev;};
struct drm_syncobj {struct dma_fence *fence;};
struct drm_exec {struct dma_resv **locked;u32 count,capacity;};
struct dma_resv_iter {struct dma_resv *resv;unsigned index;int usage;};
struct opengpu_sched_dep {struct drm_gem_object *object;int wait_usage,signal_usage;};
enum {OPENGPU_SCHED_NATIVE_BINNED=8,OPENGPU_SCHED_TESSELLATION=7,OPENGPU_SCHED_PROTECTED_TESSELLATION=9};
struct opengpu_sched_job {struct drm_sched_job base;struct opengpu_device *gpu;
    struct opengpu_joint_feedback_draw *joint_feedback;
    struct opengpu_render_context *context;const struct opengpu_vm *vm;unsigned type;
    struct opengpu_private_snapshot *native_owner;u32 native_job_segment;void *native_quarantine_refs;u32 native_quarantine_refcount;
    struct opengpu_tessellation_joint_completion *joint_report;
    enum opengpu_tessellation_joint_report_kind joint_report_kind;
    struct opengpu_tessellation_joint_geometry_completion *joint_geometry_report;
    struct dma_fence *retirement_fence,*admission_chain;bool ordinary_pending;
    struct dma_fence_chain *execution_chain;bool admission_armed;
    struct drm_gem_object **objects;u32 object_count,temporary_mapping_count;
    struct {u64 va;size_t size;} temporary_mappings[8];
    struct opengpu_buffer depth,vertex_shader,shader,texture_records,storage_records,image_records,
        counter_records,uniform_snapshot,indirect_snapshot,render_desc,commands;};
static struct native_kernel_session *running;
/* Private versioned consumers may retain a larger exact discovery table.
 * The legacy constructor/query contract below remains fixed at 96+5 words. */
#ifndef OPENGPU_NATIVE_PROFILE_STORAGE_WORDS
#define OPENGPU_NATIVE_PROFILE_STORAGE_WORDS 113
#endif
struct native_kernel_profile {struct native_kernel_profile_word words[OPENGPU_NATIVE_PROFILE_STORAGE_WORDS];
    struct opengpu_native_source_limits limits;u32 capabilities;bool advanced,missing,compressed_formats;
    u32 raster_line_width;
    bool screen_linear, fixed_depth_filtering, fp32_filtering, indexed_blend, fragment_sampler_arrays;
    bool checked_gather;
    bool interleaved_multisample;
    bool packed_stencil;
    unsigned word_count;
    struct opengpu_protected_tessellation_joint_profile joint;
    struct opengpu_protected_tessellation_joint_geometry_profile joint_geometry;
};
static struct native_kernel_profile_word native_kernel_sample_profile_word(const struct native_kernel_profile *p,
    unsigned index)
{
    /* GJP5 sits between GSS6 and the auxiliary observations in the combined table. */
    if (p->joint_geometry.available && index >= OPENGPU_NATIVE_SAMPLE_DISCOVERY_WORDS)
        index += OPENGPU_JOINT_GEOMETRY_PROFILE_WORDS;
    return p->words[index];
}
enum native_joint_uniform_source {
    NATIVE_JOINT_UNIFORM_NONE, NATIVE_JOINT_UNIFORM_RANGE,
    NATIVE_JOINT_UNIFORM_VERTEX, NATIVE_JOINT_UNIFORM_FRAGMENT, NATIVE_JOINT_FRAGMENT_FETCH,
};
struct native_kernel_record {
    struct native_kernel_record *next;unsigned index;
    struct opengpu_sched_job *job;struct dma_fence *hardware;
#ifdef OPENGPU_NATIVE_MMIO
    struct opengpu_private_snapshot *companion_owner;
    struct dma_fence *companion_hardware;
    u32 companion_code, companion_args;
    int companion_error;
    bool companion_drained, geometry_first;
#endif
    struct native_kernel_held_receipt held;
    struct native_kernel_observed_receipt observed;
    u32 joint_sequence_count,joint_directory_count,joint_write_fault_address;
    u32 joint_patch_status;
    bool captured,drained,verified,freed,joint_source_cancel,joint_timeout;
    enum native_joint_uniform_source joint_uniform_read_fault;
    void *mmio_state;
};
static int native_kernel_expected_error(const struct native_kernel_record *r)
{
    if(r->joint_source_cancel)return r->joint_timeout?-ETIMEDOUT:-ECANCELED;
    if(r->joint_patch_status==4)return -ECANCELED;
    return r->joint_write_fault_address || r->joint_uniform_read_fault || r->joint_patch_status ? -EIO : 0;
}
#ifndef OPENGPU_NATIVE_FIXTURE_SYNC_SLOTS
#define OPENGPU_NATIVE_FIXTURE_SYNC_SLOTS 3
#endif
struct native_kernel_session {bool context_destroyed;struct native_kernel_profile *profile;
    struct native_kernel_record *records,*pending_record;unsigned record_count;struct opengpu_device gpu;struct opengpu_render_context context;
    struct opengpu_render_context alternate_context;
    struct opengpu_file render;struct drm_file file;struct drm_device drm;
    struct native_original *originals;struct drm_sched_job *head,*tail;
    struct drm_syncobj sync[OPENGPU_NATIVE_FIXTURE_SYNC_SLOTS], registered_sync;u32 registered_sync_handle;
    u64 next_seq;unsigned count;
    native_kernel_source_observer observer;void *record;struct dma_fence *hardware;
    struct opengpu_sched_job *submission_allocation;
    struct opengpu_protected_tessellation_joint_profile joint_profile;
    struct opengpu_protected_tessellation_joint_geometry_profile joint_geometry_profile;
    int copy_error,wait_error,submit_error,submit_revoke_error;void (*progress)(struct native_kernel_session *);};
static struct native_kernel_record *native_session_record(struct native_kernel_session *s,unsigned index)
{if(!s)return NULL;for(struct native_kernel_record *r=s->records;r;r=r->next)if(r->index==index)return r;return NULL;}
#ifdef OPENGPU_NATIVE_MMIO
static struct opengpu_sched_job *native_mmio_record_job(struct native_kernel_session *s,unsigned index)
{struct native_kernel_record *r=native_session_record(s,index);return r?r->job:NULL;}
#endif
static void native_fixture_progress(struct opengpu_device *gpu)
{assert(running && gpu==&running->gpu);
#ifdef OPENGPU_NATIVE_MMIO
 native_mmio_progress(gpu);
#endif
 if(running->progress)running->progress(running);}
static struct native_original *original_object(struct drm_gem_object *object)
{return container_of(container_of(object,struct drm_gem_dma_object,base),struct native_original,gem);}
static struct native_original *original_handle(struct native_kernel_session *s,u32 h)
{for(struct native_original *o=s->originals;o;o=o->next)if(o->handle==h)return o;return NULL;}
static struct dma_fence *dma_fence_get(struct dma_fence *f){if(f)++f->refs;return f;}
static void dma_fence_put(struct dma_fence *f){if(f){assert(f->refs);if(!--f->refs){if(f->ops && f->ops->release)f->ops->release(f);else free(f);}}}
static void drm_gem_object_get(struct drm_gem_object *o){assert(original_object(o)->refs);++original_object(o)->refs;}
static void drm_gem_object_put(struct drm_gem_object *o)
{struct native_original *r=original_object(o);assert(r->refs);if(!--r->refs){
 dma_fence_put(r->resv.read);dma_fence_put(r->resv.write);r->resv.read=r->resv.write=NULL;
 opengpu_buffer_free(&running->gpu,&r->backing);r->gem.vaddr=NULL;}}
static struct drm_gem_dma_object *to_drm_gem_dma_obj(struct drm_gem_object *o)
{return container_of(o,struct drm_gem_dma_object,base);}
static struct drm_gem_object *drm_gem_object_lookup(struct drm_file *f,u32 h)
{struct native_original *o=original_handle(f->driver_priv->session,h);
 if(!o || !o->visible)return NULL;
 drm_gem_object_get(&o->gem.base);return &o->gem.base;}
static struct opengpu_device *dev_get_drvdata(struct opengpu_device *d){return d;}
static struct opengpu_render_context *opengpu_context_lookup(struct opengpu_file *f,u32 id)
{
    struct native_kernel_session *s=f->session;
    assert(f->lock.held);
    if(id==s->context.id)return &s->context;
    return id && id==s->alternate_context.id ? &s->alternate_context : NULL;
}
static bool dma_fence_is_signaled(struct dma_fence *f);
static struct drm_syncobj *drm_syncobj_find(struct drm_file *f,u32 h)
{
    struct native_kernel_session *s = f->driver_priv->session;
    if (h < sizeof(s->sync) / sizeof(s->sync[0]))
        return &s->sync[h];
    return h == s->registered_sync_handle ? &s->registered_sync : NULL;
}
int native_kernel_syncobj_register(struct native_kernel_session *s, u32 handle)
{
    if (!s || !handle)
        return -EINVAL;
    if (handle < sizeof(s->sync) / sizeof(s->sync[0]) || handle == s->registered_sync_handle)
        return 0;
    if (s->registered_sync_handle)
        return -EBUSY;
    s->registered_sync_handle = handle;
    return 0;
}
int native_kernel_syncobj_status(struct native_kernel_session *s, u32 handle)
{
    struct drm_syncobj *sync = s ? drm_syncobj_find(&s->file, handle) : NULL;
    if (!sync || !sync->fence)
        return -ENOENT;
    if (!dma_fence_is_signaled(sync->fence))
        return 0;
    return sync->fence->error ? sync->fence->error : 1;
}
static void drm_syncobj_put(struct drm_syncobj *s){(void)s;}
static int drm_syncobj_find_fence(struct drm_file *f,u32 h,u64 point,u64 flags,struct dma_fence **out)
{struct drm_syncobj *s=drm_syncobj_find(f,h);assert(!point&&!flags);
 if(!s || !s->fence)return -ENOENT;
 *out=dma_fence_get(s->fence);return 0;}
static int opengpu_hw_fence_wait(struct opengpu_device *gpu,struct dma_fence *f,unsigned ms,bool interruptible)
{
#ifdef OPENGPU_NATIVE_MMIO
 return native_mmio_fence_wait(gpu,f,ms,interruptible);
#else
 assert(!gpu->hw.submit_lock.held && !gpu->hw.fence_lock && ms==OPENGPU_DRAW_WAIT_MS+100 && interruptible);
 if(running->wait_error)return running->wait_error;
 return !f->signaled?-ETIMEDOUT:f->error;
#endif
}
static struct dma_fence *reservation_next(struct dma_resv_iter *c)
{assert(c->resv->locked);while(c->index<2){struct dma_fence *f=c->index++?
 (c->usage==DMA_RESV_USAGE_READ?c->resv->read:NULL):c->resv->write;if(f)return f;}return NULL;}
#define dma_resv_for_each_fence(c,r,u,f) for((c)->resv=(r),(c)->usage=(u),(c)->index=0,(f)=reservation_next(c);(f);(f)=reservation_next(c))
#define drm_exec_until_all_locked(e) for(int once=1;once;once=0)
#define drm_exec_retry_on_contention(e) ((void)(e))
static void drm_exec_init(struct drm_exec *e,int flags,int unused)
{assert(flags==3&&!unused);memset(e,0,sizeof(*e));}
static int drm_exec_prepare_obj(struct drm_exec *e,struct drm_gem_object *o,int count)
{assert(count==1);for(u32 i=0;i<e->count;i++)if(e->locked[i]==o->resv)return 0;
 if(e->count==e->capacity){u32 n=e->capacity?e->capacity*2:16;void *p=realloc(e->locked,n*sizeof(*e->locked));if(!p)return -ENOMEM;e->locked=p;e->capacity=n;}
 assert(!o->resv->locked);o->resv->locked=true;e->locked[e->count++]=o->resv;return 0;}
static void drm_exec_fini(struct drm_exec *e)
{for(u32 i=0;i<e->count;i++){assert(e->locked[i]->locked);e->locked[i]->locked=false;}free(e->locked);}
static void *vmemdup_user(const void *p,size_t bytes)
{if(running->copy_error)return (void *)(intptr_t)-EFAULT;void *r=kvzalloc(bytes,0);if(!r)return (void *)(intptr_t)-ENOMEM;memcpy(r,p,bytes);return r;}
static void *kcalloc(size_t n,size_t bytes,int flags)
{if(n>SIZE_MAX/bytes)return NULL;return kzalloc(n*bytes,flags);}
static int drm_sched_job_init(struct drm_sched_job *j,struct drm_sched_entity *entity,int n,void *owner,u64 client)
{(void)entity;(void)owner;(void)client;assert(n==1);if(running->submit_error){if(running->submit_revoke_error)idle_error=running->submit_revoke_error;return running->submit_error;}
 j->s_fence=calloc(1,sizeof(*j->s_fence));if(!j->s_fence)return -ENOMEM;
 j->s_fence->finished=(struct dma_fence){.refs=1,.seqno=++running->next_seq};return 0;}
static void drm_sched_job_cleanup(struct drm_sched_job *j){
 while(j->dependencies){struct fixture_dependency *d=j->dependencies;j->dependencies=d->next;dma_fence_put(d->fence);free(d);}
 dma_fence_put(&j->s_fence->finished);j->s_fence=NULL;}
static int drm_sched_job_add_dependency(struct drm_sched_job *j,struct dma_fence *f)
{struct fixture_dependency *d=calloc(1,sizeof(*d));if(!d){dma_fence_put(f);return -ENOMEM;}d->fence=f;d->next=j->dependencies;j->dependencies=d;return 0;}
static u64 dma_fence_context_alloc(unsigned n){static u64 context=1;u64 result=context;context+=n;return result;}
static void dma_fence_init(struct dma_fence *f,const struct dma_fence_ops *ops,spinlock_t *lock,u64 context,u64 seq)
{(void)lock;assert(context);*f=(struct dma_fence){.refs=1,.context=context,.seqno=seq,.ops=ops};}
static void dma_fence_signal(struct dma_fence *f){assert(f && !f->signaled);f->signaled=true;}
struct dma_fence_chain {struct dma_fence base;struct dma_fence *prev,*fence;};
static void fixture_chain_release(struct dma_fence *base)
{struct dma_fence_chain *c=container_of(base,struct dma_fence_chain,base);dma_fence_put(c->prev);dma_fence_put(c->fence);free(c);}
static const struct dma_fence_ops fixture_chain_ops={.release=fixture_chain_release};
static struct dma_fence_chain *dma_fence_chain_alloc(void){return kzalloc(sizeof(struct dma_fence_chain),0);}
static void dma_fence_chain_free(struct dma_fence_chain *c){kfree(c);}
static void dma_fence_chain_init(struct dma_fence_chain *c,struct dma_fence *prev,struct dma_fence *f,u64 seq)
{c->base=(struct dma_fence){.refs=1,.seqno=seq,.ops=&fixture_chain_ops};c->prev=prev;c->fence=f;}
static bool dma_fence_is_signaled(struct dma_fence *f)
{if(!f)return true;if(f->ops!=&fixture_chain_ops)return f->signaled;
 struct dma_fence_chain *c=container_of(f,struct dma_fence_chain,base);
 return dma_fence_is_signaled(c->prev)&&dma_fence_is_signaled(c->fence);}
#include "../opengpu_admission.h"
#include "native_admission_under_test.inc"
static int drm_sched_job_add_syncobj_dependency(struct drm_sched_job *j,struct drm_file *f,u32 h,u64 point)
{(void)j;(void)f;(void)h;(void)point;assert(0);return -EINVAL;}
static int drm_sched_job_add_resv_dependencies(struct drm_sched_job *j,struct dma_resv *r,int usage)
{(void)j;(void)usage;assert(r->locked);return 0;}
static void drm_sched_job_arm(struct drm_sched_job *j){assert(j->s_fence);}
static void dma_resv_add_fence(struct dma_resv *r,struct dma_fence *f,int usage)
{assert(r->locked);struct dma_fence **p=usage==DMA_RESV_USAGE_READ?&r->read:&r->write;
 dma_fence_put(*p);*p=dma_fence_get(f);}
static void drm_syncobj_replace_fence(struct drm_syncobj *s,struct dma_fence *f)
{dma_fence_put(s->fence);s->fence=dma_fence_get(f);}
static void drm_sched_entity_push_job(struct drm_sched_job *j)
{
 if(running->tail)running->tail->next=j;else running->head=j;running->tail=j;++running->count;
 struct opengpu_sched_job *job=container_of(j,struct opengpu_sched_job,base);
 if(job->type==OPENGPU_SCHED_NATIVE_BINNED || job->type==OPENGPU_SCHED_PROTECTED_TESSELLATION){
  struct native_kernel_record *r=running->pending_record;assert(r && !r->job);
  r->job=job;r->index=running->record_count++;
  struct native_kernel_record **tail=&running->records;while(*tail)tail=&(*tail)->next;*tail=r;
 }
}
static void opengpu_tessellation_job_release(struct opengpu_sched_job *j){(void)j;assert(0);}
static struct opengpu_sched_job *opengpu_sched_job_from_base(struct drm_sched_job *j)
{return container_of(j,struct opengpu_sched_job,base);}
#include "native_scheduler_under_test.inc"
static void *native_memcpy(void *to,const void *from,size_t bytes)
{for(struct native_original *o=running->originals;o;o=o->next){
 uintptr_t first=(uintptr_t)o->gem.vaddr,last=first+o->gem.base.size,p=(uintptr_t)from;
 if(o->refs && p>=first && p<=last && bytes<=last-p && running->observer){
  assert(o->resv.locked);running->observer(running->record,o->handle,p-first,(u32)bytes,from);break;}}
 return memcpy(to,from,bytes);}
/* Observe the real OS allocation only, so failure tests can inspect a retained
 * pre-enqueue quarantine container without changing its production lifetime. */
static void *native_submission_alloc(size_t bytes,int flags)
{void *p=kzalloc(bytes,flags);if(p && bytes==sizeof(struct opengpu_sched_job))running->submission_allocation=p;return p;}
int opengpu_hw_native_binned_async(struct opengpu_device *,struct opengpu_private_snapshot *,
    const struct opengpu_render_context *,u32,struct dma_fence **);
#ifdef OPENGPU_NATIVE_MMIO
int opengpu_hw_native_binned_feedback(struct opengpu_device *,struct opengpu_private_snapshot *,
    const struct opengpu_render_context *,u32,struct opengpu_joint_feedback_draw *,struct dma_fence **);
int opengpu_hw_protected_tessellation_joint_profile(const struct opengpu_device *,
    struct opengpu_protected_tessellation_joint_profile *);
int opengpu_hw_protected_tessellation_joint_async(struct opengpu_device *,
    struct opengpu_private_snapshot *,const struct opengpu_render_context *,u32,
    const struct opengpu_tessellation_scope *,struct opengpu_tessellation_joint_completion *,
    struct dma_fence **);
int opengpu_hw_protected_tessellation_joint_geometry_profile(const struct opengpu_device *,
    struct opengpu_protected_tessellation_joint_geometry_profile *);
int opengpu_hw_protected_tessellation_joint_geometry_async(struct opengpu_device *,
    struct opengpu_private_snapshot *,const struct opengpu_render_context *,u32,
    struct opengpu_tessellation_joint_geometry_completion *,struct dma_fence **);
int opengpu_hw_protected_tessellation_joint_geometry_feedback(struct opengpu_device *,
    struct opengpu_private_snapshot *,const struct opengpu_render_context *,u32,
    struct opengpu_tessellation_joint_geometry_completion *,struct opengpu_joint_feedback_draw *,
    struct dma_fence **);
#else
static int opengpu_hw_native_binned_feedback(struct opengpu_device *gpu,
    struct opengpu_private_snapshot *owner, const struct opengpu_render_context *context,
    u32 segment, struct opengpu_joint_feedback_draw *feedback, struct dma_fence **fence)
{
    (void)gpu; (void)owner; (void)context; (void)segment; (void)feedback; (void)fence;
    return -EOPNOTSUPP;
}

static int opengpu_hw_protected_tessellation_joint_profile(const struct opengpu_device *gpu,
    struct opengpu_protected_tessellation_joint_profile *profile)
{
    if (!running || gpu != &running->gpu || !running->joint_profile.available)
        return -EOPNOTSUPP;
    *profile = running->joint_profile;
    return 0;
}

struct opengpu_tessellation_scope;
static int opengpu_hw_protected_tessellation_joint_async(struct opengpu_device *gpu,
    struct opengpu_private_snapshot *owner, const struct opengpu_render_context *context,
    u32 segment, const struct opengpu_tessellation_scope *scope,
    struct opengpu_tessellation_joint_completion *report, struct dma_fence **fence)
{
    struct opengpu_protected_tessellation_joint_host_command command;
    int ret;

    assert(running && gpu == &running->gpu && report && !scope && !running->hardware);
    mutex_lock(&gpu->hw.submit_lock);
    ret = opengpu_protected_tessellation_joint_command_locked(owner, gpu, context, segment, &command);
    if (!ret)
        ret = opengpu_private_snapshot_invalidate_locked(owner, gpu, context);
    mutex_unlock(&gpu->hw.submit_lock);
    if (ret)
        return ret;
    assert(command.opcode == 15 && command.height == context->id);
    *fence = calloc(1, sizeof(**fence));
    if (!*fence)
        return -ENOMEM;
    (*fence)->refs = 1;
    (*fence)->seqno = ++running->next_seq;
    running->hardware = *fence;
    return 0;
}
static int opengpu_hw_protected_tessellation_joint_geometry_profile(const struct opengpu_device *gpu,
    struct opengpu_protected_tessellation_joint_geometry_profile *profile)
{
    if (!running || gpu != &running->gpu ||
        !opengpu_protected_tessellation_joint_geometry_profile_valid(&running->joint_geometry_profile))
        return -EOPNOTSUPP;
    *profile = running->joint_geometry_profile;
    return 0;
}
#endif
#ifndef OPENGPU_NATIVE_MMIO
static unsigned geometry_async_calls;
static void *geometry_expected_owner;
static u32 geometry_expected_segment;
static struct opengpu_tessellation_joint_geometry_completion *geometry_expected_report;
static int opengpu_hw_protected_tessellation_joint_geometry_async(struct opengpu_device *gpu,
    struct opengpu_private_snapshot *owner,const struct opengpu_render_context *context,
    u32 segment,struct opengpu_tessellation_joint_geometry_completion *report,struct dma_fence **fence)
{
    if(geometry_expected_owner)
        assert(owner==geometry_expected_owner && segment==geometry_expected_segment && report==geometry_expected_report);
    assert(running && gpu==&running->gpu &&
        (context==&running->context || context==&running->alternate_context) && report && !running->hardware);
    ++geometry_async_calls;
    *fence=calloc(1,sizeof(**fence));
    if(!*fence)return -ENOMEM;
    (*fence)->refs=1;(*fence)->seqno=++running->next_seq;running->hardware=*fence;
    return 0;
}
static int opengpu_hw_protected_tessellation_joint_geometry_feedback(struct opengpu_device *gpu,
    struct opengpu_private_snapshot *owner, const struct opengpu_render_context *context,
    u32 segment, struct opengpu_tessellation_joint_geometry_completion *report,
    struct opengpu_joint_feedback_draw *feedback, struct dma_fence **fence)
{
    (void)gpu; (void)owner; (void)context; (void)segment; (void)report; (void)feedback; (void)fence;
    return -EOPNOTSUPP;
}
#endif
#define kzalloc native_submission_alloc
#define memcpy native_memcpy
#include "native_submit_under_test.inc"
#undef memcpy
#undef kzalloc
struct opengpu_kernel_launch;
struct opengpu_command_events;
/* The native fixture creates the VM directly. Mirror the context registry
 * used by the Linux reset notifier, independently of numeric context IDs. */
static void native_register_vm(struct opengpu_device *gpu,struct opengpu_vm *vm)
{
    unsigned long flags;
    vm->owner_cookie=dma_fence_context_alloc(1);
    spin_lock_irqsave(&gpu->hw.fence_lock,flags);
    vm->reset_next=gpu->hw.reset_contexts;
    gpu->hw.reset_contexts=vm;
    spin_unlock_irqrestore(&gpu->hw.fence_lock,flags);
}
static int native_kernel_destroy_context_vms(struct native_kernel_session *s)
{
    if(s->context_destroyed)return 0;
    /* Both registered contexts belong to this isolated session. */
    unsigned long flags;
    spin_lock_irqsave(&s->gpu.hw.fence_lock,flags);
    s->gpu.hw.reset_contexts=NULL;
    s->alternate_context.vm.reset_next=NULL;
    spin_unlock_irqrestore(&s->gpu.hw.fence_lock,flags);
    int error=opengpu_mmu_vm_destroy(&s->gpu,&s->context.vm);
    if(!error)error=opengpu_mmu_vm_destroy(&s->gpu,&s->alternate_context.vm);
    if(!error)error=opengpu_mmu_fini(&s->gpu);
    if(!error)s->context_destroyed=true;
    return error;
}
#ifdef OPENGPU_NATIVE_MMIO
#include "opengpu_native_mmio_fixture.inc"
#else
static bool opengpu_hw_execution_busy(struct opengpu_device *gpu)
{assert(gpu->hw.submit_lock.held);return running->hardware!=NULL;}
static int opengpu_hw_unified_submit_locked(struct opengpu_device *gpu,
    const struct opengpu_kernel_launch *launch,const struct opengpu_command_events *events,
    u32 opcode,u32 source,u32 destination,u32 bytes,u32 pattern,u32 sample_mode,
    u32 width,u32 height,u32 source_stride,u32 destination_stride,u64 expected_bytes,
    const struct opengpu_vm *vm,u32 delay,const void *joint,struct dma_fence **output)
{
    assert(gpu->hw.submit_lock.held && !gpu->hw.fence_lock && !launch && !events && !joint);
    assert(opcode==7 && !(source&63) && (u64)destination+((u64)pattern<<32)==(u64)source+512);
    assert(bytes==512 && !sample_mode && width==running->context.id && !height && !source_stride && !destination_stride);
    assert(!expected_bytes && vm==&running->context.vm && !delay && !running->hardware);
    *output=calloc(1,sizeof(**output));if(!*output)return -ENOMEM;
    (*output)->refs=1;(*output)->seqno=++running->next_seq;running->hardware=*output;
    return 0;
}
#include "native_enqueue_under_test.inc"
#endif
static u32 native_profile_read(void *opaque,u32 address)
{
    struct native_kernel_profile *p=opaque;
    for(unsigned i=0;i<p->word_count;i++)if(p->words[i].address==address)return p->words[i].value;
    p->missing=true;return 0;
}
struct native_kernel_profile *native_kernel_profile_create(
    const struct native_kernel_profile_word *words,size_t count,
    const struct native_kernel_profile_word *registers,size_t register_count)
{
    const u32 bases[]={0x360,0x160,0x340,0x240,0x260,0x280,0x3a0,0x4c0,0x4e0,0x300};
    const unsigned lengths[]={16,8,8,8,8,8,16,8,8,8};
    const u32 extra[]={GPU_REG_ID,GPU_REG_CAPABILITIES,GPU_REG_BIN_CAPABILITY_PTR,0x320,GPU_REG_SHADER_CONFIG};
    struct native_kernel_profile *p;
    if(!words || count!=96 || !registers || register_count!=5)return NULL;
    p=calloc(1,sizeof(*p));if(!p)return NULL;
    memcpy(p->words,words,96*sizeof(*words));memcpy(p->words+96,registers,5*sizeof(*registers));
    p->word_count=101;
    for(unsigned i=0;i<101;i++){
        bool allowed=false;
        for(unsigned j=0;j<i;j++)if(p->words[j].address==p->words[i].address)goto fail;
        if(i<96){for(unsigned b=0;b<10;b++)if(p->words[i].address>=bases[b] &&
            p->words[i].address<bases[b]+4*lengths[b] && !(p->words[i].address&3))allowed=true;
        }else for(unsigned j=0;j<5;j++)if(p->words[i].address==extra[j])allowed=true;
        if(!allowed)goto fail;
    }
    u32 id=native_profile_read(p,GPU_REG_ID),flags=native_profile_read(p,0x368);
    p->capabilities=native_profile_read(p,GPU_REG_CAPABILITIES);
    if((id&0xffff0000u)!=0x47550000u || native_profile_read(p,0x360)!=OPENGPU_COMPUTE_RESOURCE_MAGIC ||
        native_profile_read(p,0x364)!=16 || flags!=0x3ffff ||
        !opengpu_read_native_source_limits(id,flags,p->capabilities,0x1000,p,native_profile_read,&p->limits) ||
        !p->limits.available ||
        !opengpu_read_native_advanced_blend_support(id,flags,p->capabilities,0x1000,p,native_profile_read,&p->advanced) ||
        !p->advanced || p->missing)goto fail;
    if(!opengpu_native_source_shader_config_valid(&p->limits,p->capabilities,
        native_profile_read(p,GPU_REG_SHADER_CONFIG)))goto fail;
    return p;
fail:free(p);return NULL;
}
#ifdef OPENGPU_NATIVE_MMIO
struct native_kernel_profile *native_kernel_joint_profile_create(
    const struct native_kernel_profile_word *words,size_t count,
    const struct native_kernel_profile_word *registers,size_t register_count)
{
    /* The dedicated protected target advertises the base blocks, descriptor
     * preflight, protected shader admission and GJP1 in this wire order. */
    static const struct {u32 base,words;} blocks[] = {
        {0x360,16},{0x160,8},{0x340,8},{0x240,8},{0x260,8},{0x280,8},{0x3a0,16},
        {OPENGPU_NATIVE_PREFLIGHT_CAPABILITIES,8},{0x300,8},
        {OPENGPU_TESS_JOINT_HOST_PROFILE_BASE,OPENGPU_TESS_JOINT_HOST_PROFILE_WORDS},
    };
    static const u32 extra[] = {
        GPU_REG_ID,GPU_REG_CAPABILITIES,GPU_REG_BIN_CAPABILITY_PTR,0x320,GPU_REG_SHADER_CONFIG,
    };
    size_t index=0;
    if(!words || !registers || register_count!=sizeof(extra)/sizeof(extra[0]) ||
        count>OPENGPU_NATIVE_PROFILE_STORAGE_WORDS-register_count)return NULL;
    for(size_t block=0;block<sizeof(blocks)/sizeof(blocks[0]);++block)
        for(u32 offset=0;offset<blocks[block].words;++offset)
            if(index>=count || words[index++].address!=blocks[block].base+4u*offset)return NULL;
    if(index!=count)return NULL;
    for(size_t i=0;i<register_count;++i)
        if(registers[i].address!=extra[i])return NULL;
    struct native_kernel_profile *p=calloc(1,sizeof(*p));
    if(!p)return NULL;
    memcpy(p->words,words,count*sizeof(*words));
    memcpy(p->words+count,registers,register_count*sizeof(*registers));
    p->word_count=count+register_count;
    u32 id=native_profile_read(p,GPU_REG_ID);
    u32 flags=native_profile_read(p,OPENGPU_COMPUTE_RESOURCE_REG_FLAGS);
    u32 source_flags=flags & ~OPENGPU_COMPUTE_RESOURCE_JOINT_TESSELLATION_V1;
    p->capabilities=native_profile_read(p,GPU_REG_CAPABILITIES);
    bool preflight;
    struct opengpu_compute_shared_limits shared;
    if((id&0xffff0000u)!=0x47550000u ||
        !opengpu_read_native_preflight_support(id,flags,p->capabilities,0x1000,p,native_profile_read,&preflight) ||
        !preflight ||
        !opengpu_read_native_source_limits(id,source_flags,p->capabilities,0x1000,p,native_profile_read,&p->limits) ||
        !opengpu_read_native_advanced_blend_support(id,flags,p->capabilities,0x1000,p,native_profile_read,&p->advanced) ||
        !opengpu_read_tessellation_joint_profile(flags,p->capabilities,0x1000,&p->limits,
            p->advanced,false,p,native_profile_read,&p->joint) ||
        !opengpu_protected_tessellation_joint_profile_valid(&p->joint) ||
        !opengpu_read_compute_shared_limits(id,0x1000,flags,p,native_profile_read,&shared) ||
        !shared.discovered || shared.base!=OPENGPU_TESS_JOINT_HOST_LDS_BASE ||
        shared.bytes!=OPENGPU_TESS_JOINT_HOST_LDS_BYTES ||
        !opengpu_native_source_shader_config_valid(&p->limits,p->capabilities,
            native_profile_read(p,GPU_REG_SHADER_CONFIG)) || p->missing){
        free(p);
        return NULL;
    }
    return p;
}
struct native_kernel_profile *native_kernel_joint_geometry_profile_create(
    const struct native_kernel_profile_word *words,size_t count,
    const struct native_kernel_profile_word *registers,size_t register_count)
{
    static const struct {u32 base,words;} blocks[] = {
        {0x360,16},{0x160,8},{0x340,8},{0x240,8},{0x260,8},{0x280,8},{0x3a0,16},
        {OPENGPU_NATIVE_ADVANCED_BLEND_CAPABILITIES,OPENGPU_NATIVE_ADVANCED_BLEND_WORDS},
        {OPENGPU_NATIVE_PREFLIGHT_CAPABILITIES,8},{0x300,8},
        {OPENGPU_NATIVE_GEOMETRY_TRANSPORT_CAPABILITIES,8},
        {OPENGPU_NATIVE_SAMPLE_TRANSPORT_CAPABILITIES,OPENGPU_NATIVE_SAMPLE_TRANSPORT_WORDS},
        {OPENGPU_JOINT_GEOMETRY_PROFILE_BASE,OPENGPU_JOINT_GEOMETRY_PROFILE_WORDS},
    };
    static const u32 extra[] = {
        GPU_REG_ID,GPU_REG_CAPABILITIES,GPU_REG_BIN_CAPABILITY_PTR,0x320,GPU_REG_SHADER_CONFIG,
    };
    size_t index=0;
    if(!words || !registers || register_count!=sizeof(extra)/sizeof(extra[0]) ||
        count>OPENGPU_NATIVE_PROFILE_STORAGE_WORDS-register_count)return NULL;
    const bool sample_words = count == OPENGPU_NATIVE_SAMPLE_DISCOVERY_WORDS + OPENGPU_JOINT_GEOMETRY_PROFILE_WORDS;
    const bool advanced_words = sample_words || count == 100 + OPENGPU_NATIVE_ADVANCED_BLEND_WORDS;
    for(size_t block=0;block<sizeof(blocks)/sizeof(blocks[0]);++block) {
        if(!advanced_words && blocks[block].base==OPENGPU_NATIVE_ADVANCED_BLEND_CAPABILITIES)continue;
        if(!sample_words && blocks[block].base==OPENGPU_NATIVE_SAMPLE_TRANSPORT_CAPABILITIES)continue;
        for(u32 offset=0;offset<blocks[block].words;++offset)
            if(index>=count || words[index++].address!=blocks[block].base+4u*offset)return NULL;
    }
    if(index!=count)return NULL;
    for(size_t i=0;i<register_count;++i)
        if(registers[i].address!=extra[i])return NULL;
    struct native_kernel_profile *p=calloc(1,sizeof(*p));
    if(!p)return NULL;
    memcpy(p->words,words,count*sizeof(*words));
    memcpy(p->words+count,registers,register_count*sizeof(*registers));
    p->word_count=count+register_count;
    for(size_t i=0;i<p->word_count;++i)
        for(size_t j=0;j<i;++j)if(p->words[j].address==p->words[i].address)goto fail;
    u32 id=native_profile_read(p,GPU_REG_ID);
    u32 flags=native_profile_read(p,OPENGPU_COMPUTE_RESOURCE_REG_FLAGS);
    u32 source_flags=opengpu_native_profile_flags(flags) & ~(OPENGPU_COMPUTE_RESOURCE_JOINT_TESSELLATION_V1|
        OPENGPU_COMPUTE_RESOURCE_JOINT_TESSELLATION_GEOMETRY_V1|
        OPENGPU_COMPUTE_RESOURCE_CHECKED_TEXTURE_NAMESPACE_V1);
    p->capabilities=native_profile_read(p,GPU_REG_CAPABILITIES);
    bool layered=false,sample=false;
    struct opengpu_compute_shared_limits shared;
    bool geometry_ok=sample_words ?
        opengpu_read_native_sample_transport_limits(id,flags,p->capabilities,0x1000,
            p,native_profile_read,&p->limits,&layered,&sample) :
        opengpu_native_geometry_transport_limits_impl(id,source_flags,p->capabilities,0xfffffu,
            0x1000,p,native_profile_read,&p->limits,&layered);
    bool advanced_ok=opengpu_read_native_advanced_blend_support(id,flags,p->capabilities,0x1000,
        p,native_profile_read,&p->advanced) && p->advanced==advanced_words;
    bool profile_ok=opengpu_read_tessellation_joint_geometry_profile(flags,p->capabilities,0x1000,&p->limits,
        p->advanced,sample,p,native_profile_read,&p->joint_geometry);
    bool shared_ok=opengpu_read_compute_shared_limits(id,0x1000,flags,p,native_profile_read,&shared);
    u32 expected_flags=0x8b67ffu | (p->joint_geometry.checked_textures ?
        OPENGPU_COMPUTE_RESOURCE_CHECKED_TEXTURE_NAMESPACE_V1 : 0u) |
        (p->advanced ? OPENGPU_COMPUTE_RESOURCE_NATIVE_ADVANCED_BLEND_V1 : 0u);
    if(sample_words) {
        expected_flags=OPENGPU_NATIVE_SAMPLE_JOINT_GEOMETRY_FLAGS;
        if(!sample || !p->joint_geometry.checked_textures || native_profile_read(p,0x398)!=128*1024)
            goto fail;
    }
    if((id&0xffff0000u)!=0x47550000u || opengpu_native_profile_flags(flags)!=expected_flags ||
        !geometry_ok || !layered || !advanced_ok || !profile_ok ||
        !opengpu_protected_tessellation_joint_geometry_profile_valid(&p->joint_geometry) ||
        !shared_ok || !shared.discovered || shared.base!=OPENGPU_TESS_JOINT_HOST_LDS_BASE ||
        shared.bytes!=OPENGPU_TESS_JOINT_HOST_LDS_BYTES ||
        !opengpu_native_source_shader_config_valid(&p->limits,p->capabilities,
            native_profile_read(p,GPU_REG_SHADER_CONFIG)) || p->missing)goto fail;
    return p;
fail:free(p);return NULL;
}
#endif
void native_kernel_profile_destroy(struct native_kernel_profile *p){free(p);}
int native_kernel_profile_query(const struct native_kernel_profile *p,uint32_t param,uint64_t *output)
{
    u64 value=0;
    if(!p || !output || !p->limits.available || p->missing)return -EINVAL;
    if(param==OPENGPU_PARAM_GRAPHICS_TEXEL_FETCH_BOUNDS) value=p->limits.texel_fetch_bounds;
    else if(param==OPENGPU_PARAM_VERTEX_ATTRIBUTE_BOUNDS) value=p->limits.vertex_bounds;
    else if(param==OPENGPU_PARAM_GRAPHICS_UNIFORM_BOUNDS) value=p->limits.uniform_bounds;
    else if(param==OPENGPU_PARAM_IMAGE_DIMENSIONS) {
        for(unsigned i=0;i<p->word_count;i++)
            if(p->words[i].address==OPENGPU_COMPUTE_RESOURCE_REG_FLAGS)
                value=opengpu_image_dimensions_supported(p->words[i].value,p->capabilities,p->limits.fragment_buffers);
    }
    else if(param==OPENGPU_PARAM_NATIVE_FRAGMENT_BUFFERS || param==OPENGPU_PARAM_NATIVE_FRAGMENT_IMAGES)
        value=p->limits.fragment_buffers;
    else if(param==OPENGPU_PARAM_DRIVER_FEATURES) {
        if (p->joint_geometry.available) {
            value = OPENGPU_DRIVER_FEATURE_TESS_JOINT_GEOMETRY;
            if (p->joint_geometry.checked_textures && p->checked_gather)
                value |= OPENGPU_DRIVER_FEATURE_NATIVE_TEXTURE_GATHER;
            if (p->joint_geometry.checked_textures && p->compressed_formats)
                value |= OPENGPU_DRIVER_FEATURE_NATIVE_COMPRESSED_TEXTURES;
            if (p->joint_geometry.transform_feedback)
                value |= OPENGPU_DRIVER_FEATURE_NATIVE_VERTEX_FEEDBACK;
            if (opengpu_native_sample_center_coverage(&p->limits))
                value |= OPENGPU_DRIVER_FEATURE_NATIVE_FRAGMENT_TEXTURES;
            if ((value & OPENGPU_DRIVER_FEATURE_NATIVE_FRAGMENT_TEXTURES) && p->fragment_sampler_arrays)
                value |= OPENGPU_DRIVER_FEATURE_NATIVE_FRAGMENT_SAMPLER_ARRAYS;
            if ((value & OPENGPU_DRIVER_FEATURE_NATIVE_FRAGMENT_TEXTURES) && p->interleaved_multisample)
                value |= OPENGPU_DRIVER_FEATURE_NATIVE_INTERLEAVED_MULTISAMPLE;
            if (p->packed_stencil &&
                (p->joint_geometry.checked_textures || (value & OPENGPU_DRIVER_FEATURE_NATIVE_FRAGMENT_TEXTURES)))
                value |= OPENGPU_DRIVER_FEATURE_NATIVE_PACKED_STENCIL;
        } else if (!p->joint.available)
            value = OPENGPU_DRIVER_FEATURE_NATIVE_BINNED;
        if (p->screen_linear)
            value |= OPENGPU_DRIVER_FEATURE_NATIVE_SCREEN_LINEAR;
        if (p->fixed_depth_filtering)
            value |= OPENGPU_DRIVER_FEATURE_NATIVE_FIXED_DEPTH_FILTERING;
        if (p->fp32_filtering)
            value |= OPENGPU_DRIVER_FEATURE_NATIVE_FP32_FILTERING;
        if (p->indexed_blend)
            value |= OPENGPU_DRIVER_FEATURE_NATIVE_INDEXED_BLEND;
    }
    else if(param==OPENGPU_PARAM_CAPABILITIES)value=p->capabilities;
    else if(param==OPENGPU_PARAM_CONTEXT_RESET_SUPPORT)value=!!(p->capabilities & GPU_CAP_UNIFIED_RESET);
    else if(param==OPENGPU_PARAM_NATIVE_RASTER_LINE_WIDTH && p->raster_line_width)value=p->raster_line_width;
    else if(param==OPENGPU_PARAM_NATIVE_VERTEX_TEXTURES)value=opengpu_native_sample_center_coverage(&p->limits);
    else if(param==OPENGPU_PARAM_SHADER_CONFIG){
        for(unsigned i=0;i<p->word_count;i++)if(p->words[i].address==GPU_REG_SHADER_CONFIG)value=p->words[i].value;
    }
    else if(param==OPENGPU_PARAM_NATIVE_LAYOUT && !p->joint.available && !p->joint_geometry.available){
        const struct opengpu_native_binned_host_caps *c=&p->limits.frame;
        value=p->limits.capacity;
#define SLOT(field,shift) value|=(u64)((c->words[OPENGPU_NATIVE_BINNED_HOST_##field##_WORD]&OPENGPU_NATIVE_BINNED_HOST_##field##_MASK)>>OPENGPU_NATIVE_BINNED_HOST_##field##_SHIFT)<<shift
        SLOT(ATTRIBUTES,OPENGPU_NATIVE_LAYOUT_ATTRIBUTES_SHIFT);
        SLOT(BINDINGS,OPENGPU_NATIVE_LAYOUT_BINDINGS_SHIFT);
        SLOT(VARYINGS,OPENGPU_NATIVE_LAYOUT_VARYINGS_SHIFT);
        SLOT(COLORS,OPENGPU_NATIVE_LAYOUT_COLORS_SHIFT);
#undef SLOT
        value|=(u64)OPENGPU_NATIVE_LAYOUT_VERTEX_VERSIONS<<OPENGPU_NATIVE_LAYOUT_VERTEX_VERSIONS_SHIFT;
        value|=(u64)OPENGPU_NATIVE_LAYOUT_FRAGMENT_VERSIONS<<OPENGPU_NATIVE_LAYOUT_FRAGMENT_VERSIONS_SHIFT;
    }else if(param==OPENGPU_PARAM_NATIVE_LAYOUT)
        value=0;
    else if(param>=OPENGPU_PARAM_NATIVE_CAPS_BASE && param<OPENGPU_PARAM_NATIVE_CAPS_BASE+8)
        value=(p->joint.available||p->joint_geometry.available)?0:p->limits.frame.words[param-OPENGPU_PARAM_NATIVE_CAPS_BASE];
    else if(param>=OPENGPU_PARAM_TESS_JOINT_PROFILE_BASE &&
        param<OPENGPU_PARAM_TESS_JOINT_PROFILE_BASE+OPENGPU_PARAM_TESS_JOINT_PROFILE_WORDS)
        value=opengpu_tessellation_joint_profile_word(&p->joint,param-OPENGPU_PARAM_TESS_JOINT_PROFILE_BASE);
    else if(param>=OPENGPU_PARAM_TESS_JOINT_FRAME_BASE &&
        param<OPENGPU_PARAM_TESS_JOINT_FRAME_BASE+OPENGPU_PARAM_TESS_JOINT_FRAME_WORDS)
        value=p->joint.available?p->limits.frame.words[param-OPENGPU_PARAM_TESS_JOINT_FRAME_BASE]:0;
    else if(param>=OPENGPU_PARAM_TESS_JOINT_GEOMETRY_PROFILE_BASE &&
        param<OPENGPU_PARAM_TESS_JOINT_GEOMETRY_PROFILE_BASE+OPENGPU_PARAM_TESS_JOINT_GEOMETRY_PROFILE_WORDS)
        value=p->joint_geometry.available ?
            opengpu_tessellation_joint_geometry_profile_word(p->joint_geometry.version, p->joint_geometry.advanced_blend,
                param-OPENGPU_PARAM_TESS_JOINT_GEOMETRY_PROFILE_BASE):0;
    else if(param>=OPENGPU_PARAM_TESS_JOINT_GEOMETRY_FRAME_BASE &&
        param<OPENGPU_PARAM_TESS_JOINT_GEOMETRY_FRAME_BASE+OPENGPU_PARAM_TESS_JOINT_GEOMETRY_FRAME_WORDS)
        value=p->joint_geometry.available?p->limits.frame.words[param-OPENGPU_PARAM_TESS_JOINT_GEOMETRY_FRAME_BASE]:0;
    else if(param>=OPENGPU_PARAM_NATIVE_SAMPLE_BASE &&
        param<OPENGPU_PARAM_NATIVE_SAMPLE_BASE+OPENGPU_PARAM_NATIVE_SAMPLE_WORDS)
        value=opengpu_native_sample_center_coverage(&p->limits) ?
            native_kernel_sample_profile_word(p,param-OPENGPU_PARAM_NATIVE_SAMPLE_BASE).value : 0;
    else return -EINVAL;
    *output=value;return 0;
}
struct native_kernel_session *native_kernel_session_create(uint32_t id)
{
    struct native_kernel_session *s=calloc(1,sizeof(*s));if(!s)return NULL;
    running=s;s->gpu.hw.capabilities=GPU_CAP_UNIFIED_COMMANDS|GPU_CAP_COMPUTE_SCALAR_FPU|GPU_CAP_PROTECTED_VM_STATE;
    s->gpu.hw.native_sources.available=true;s->gpu.hw.native_sources.capacity=128;
    s->gpu.hw.native_sources.engines=4;s->gpu.hw.native_descriptor_preflight=true;
    s->context=(struct opengpu_render_context){.gpu=&s->gpu,.id=id,.references=1};
    s->render.session=s;s->render.gpu=&s->gpu;s->file.driver_priv=&s->render;s->drm.dev=&s->gpu;
    if(opengpu_mmu_init(&s->gpu) || opengpu_mmu_vm_create(&s->gpu,&s->context.vm)){free(s);return NULL;}
    native_register_vm(&s->gpu,&s->context.vm);
    opengpu_admission_init(&s->gpu);copy_gpu=&s->gpu;return s;
}
struct native_kernel_session *native_kernel_session_create_profile(uint32_t id,const struct native_kernel_profile *p)
{
    struct native_kernel_session *s;
    if(!p || !p->limits.available || p->missing)return NULL;
    s=native_kernel_session_create(id);if(!s)return NULL;
    s->profile=malloc(sizeof(*p));if(!s->profile){native_kernel_session_destroy(s);return NULL;}
    *s->profile=*p;s->gpu.hw.capabilities=p->capabilities;
    s->gpu.hw.compute_resource_flags=native_profile_read(s->profile,OPENGPU_COMPUTE_RESOURCE_REG_FLAGS);
    s->gpu.hw.native_sources.available=p->limits.available;
    s->gpu.hw.native_sources.vertex_bounds=p->limits.vertex_bounds;
    s->gpu.hw.native_sources.texel_fetch_bounds=p->limits.texel_fetch_bounds;
    s->gpu.hw.native_sources.uniform_bounds=p->limits.uniform_bounds;
    s->gpu.hw.native_sources.fragment_buffers=p->limits.fragment_buffers;
    s->gpu.hw.native_sources.capacity=p->limits.capacity;s->gpu.hw.native_sources.engines=p->limits.engines;
    s->gpu.hw.native_sources.frame=p->limits.frame;s->gpu.hw.native_advanced_blend_transport=p->advanced;
    if (opengpu_native_sample_center_coverage(&p->limits)) {
        s->gpu.hw.native_sources=p->limits;
        s->gpu.hw.native_layered_transport=true;
        s->gpu.hw.native_sample_transport=true;
        s->gpu.hw.native_screen_linear=p->screen_linear;
    }
    s->joint_geometry_profile=p->joint_geometry;
    s->gpu.hw.native_compressed_texture_formats=p->compressed_formats;
    s->gpu.hw.native_fixed_depth_filtering=p->fixed_depth_filtering;
    s->gpu.hw.native_fp32_filtering=p->fp32_filtering;
    s->gpu.hw.native_fragment_sampler_arrays=p->fragment_sampler_arrays;
    s->gpu.hw.native_interleaved_multisample=p->interleaved_multisample;
    s->gpu.hw.native_packed_stencil=p->packed_stencil;
    s->gpu.hw.native_indexed_blend=p->indexed_blend;
#ifdef OPENGPU_NATIVE_MMIO
    s->gpu.hw.joint_tessellation=p->joint;
    s->gpu.hw.joint_geometry=p->joint_geometry;
    s->context.vm.reserve_joint_lds=s->context.vm.enabled && (p->joint.available||p->joint_geometry.available);
#endif
    return s;
}
int native_kernel_session_add_context(struct native_kernel_session *s,uint32_t id)
{
    if(!s || !id || id==s->context.id || s->alternate_context.id || s->records || s->context_destroyed)
        return -EINVAL;
    struct opengpu_render_context *context=&s->alternate_context;
    int error=opengpu_mmu_vm_create(&s->gpu,&context->vm);
    if(error)return error;
    context->gpu=&s->gpu;
    context->id=id;
    context->references=1;
    context->vm.reserve_joint_lds=s->context.vm.reserve_joint_lds;
    native_register_vm(&s->gpu,&context->vm);
    return 0;
}
void *native_kernel_original_allocate(struct native_kernel_session *s,uint32_t h,uint64_t bytes)
{
    struct native_original *o;
    if(!s || !h || !bytes || (bytes&4095) || bytes>SIZE_MAX)return NULL;
    /* DRM can recycle a closed handle while an older job holds the object.
     * The newest allocation heads the lookup list. Jobs keep GEM pointers. */
    o=original_handle(s,h);
    if(o && o->visible)return NULL;
    running=s;o=calloc(1,sizeof(*o));if(!o)return NULL;
    if(opengpu_buffer_alloc(&s->gpu,&o->backing,(size_t)bytes)){free(o);return NULL;}
    o->gem.base=(struct drm_gem_object){.resv=&o->resv,.size=(size_t)bytes};
    o->gem.vaddr=o->backing.cpu;o->gem.dma_addr=o->backing.dma;
    o->handle=h;o->refs=1;o->visible=true;o->next=s->originals;s->originals=o;
    return o->gem.vaddr;
}
int native_kernel_original_close(struct native_kernel_session *s,uint32_t h)
{
    struct native_original *o=s?original_handle(s,h):NULL;
    if(!o || !o->visible)return -ENOENT;
    running=s;o->visible=false;drm_gem_object_put(&o->gem.base);return 0;
}
int native_kernel_original_refcount(struct native_kernel_session *s,uint32_t h)
{struct native_original *o=s?original_handle(s,h):NULL;return o?(int)o->refs:-ENOENT;}
int native_kernel_original_physical(struct native_kernel_session *s,uint32_t h,uint64_t *physical,uint64_t *bytes)
{struct native_original *o=s?original_handle(s,h):NULL;if(!o || !o->refs || !physical || !bytes)return -ENOENT;
 *physical=o->gem.dma_addr;*bytes=o->gem.base.size;return 0;}
static int native_kernel_submit_record(struct native_kernel_session *s,void *request,
    int (*submit)(struct drm_device *,void *,struct drm_file *),
    native_kernel_source_observer observer,void *record)
{
    if(!s || !request)return -EINVAL;
    struct native_kernel_record *prepared=calloc(1,sizeof(*prepared));if(!prepared)return -ENOMEM;
    assert(!s->pending_record);s->pending_record=prepared;
    running=s;copy_gpu=&s->gpu;s->observer=observer;s->record=record;
    int ret=submit(&s->drm,request,&s->file);
    if(ret){assert(!prepared->job);free(prepared);}else assert(prepared->job);
    s->pending_record=NULL;s->observer=NULL;s->record=NULL;return ret;
}
int native_kernel_submit(struct native_kernel_session *s,struct drm_opengpu_submit_native_binned *request,
    native_kernel_source_observer observer,void *record)
{
    return native_kernel_submit_record(s,request,opengpu_native_binned_ioctl,observer,record);
}
int native_kernel_submit_joint(struct native_kernel_session *s,struct drm_opengpu_submit_tessellation_joint *request,
    native_kernel_source_observer observer,void *record)
{
    return native_kernel_submit_record(s,request,opengpu_protected_tessellation_joint_ioctl,observer,record);
}
int native_kernel_submit_joint_geometry(struct native_kernel_session *s,
    struct drm_opengpu_submit_tessellation_joint_geometry *request,
    native_kernel_source_observer observer,void *record)
{
    return native_kernel_submit_record(s,request,opengpu_protected_tessellation_joint_geometry_ioctl,observer,record);
}
static struct opengpu_sched_job *native_record(struct native_kernel_session *s,unsigned index)
{struct drm_sched_job *j=s->head;while(index-- && j)j=j->next;return j?opengpu_sched_job_from_base(j):NULL;}
int native_kernel_run(struct native_kernel_session *s,unsigned index)
{
    struct opengpu_sched_job *j=s?native_record(s,index):NULL;struct dma_fence *fence=NULL;
    if(!j)return -ENOENT;
    (void)native_session_record(s,index);
    running=s;copy_gpu=&s->gpu;
    for(struct fixture_dependency *d=j->base.dependencies;d;d=d->next)if(!dma_fence_is_signaled(d->fence))return -EBUSY;
    if (j->type == OPENGPU_SCHED_PROTECTED_TESSELLATION &&
        (j->joint_report || j->joint_geometry_report)) {
        fence = opengpu_protected_tessellation_job_run(j);
        return IS_ERR(fence) ? PTR_ERR(fence) : 0;
    }
    if(j->type!=OPENGPU_SCHED_NATIVE_BINNED){
        int ret=opengpu_hw_snapshot_submission_lock(&s->gpu);
        if(!ret)mutex_unlock(&s->gpu.hw.submit_lock);
        return ret;
    }
    fence=opengpu_native_binned_job_run(j);
    return IS_ERR(fence)?PTR_ERR(fence):0;
}
/* CPU control peer only. Final active execution uses actual DUT held/retired
 * receipts and the real hardware drain, never this synthetic completion. */
static void native_cpu_complete(struct native_kernel_session *s,struct drm_sched_job *base,int error)
{
    if(s->hardware){s->hardware->error=error;s->hardware->signaled=true;dma_fence_put(s->hardware);s->hardware=NULL;}
    s->gpu.hw.native_pending_owner=NULL;
    assert(!base->s_fence->finished.signaled);
    base->s_fence->finished.error=error;base->s_fence->finished.signaled=true;
}
int native_kernel_retire(struct native_kernel_session *s,unsigned index,int error)
{
    struct drm_sched_job **link=s?&s->head:NULL;
    if(!link)return -EINVAL;
    while(index-- && *link)link=&(*link)->next;
    if(!*link)return -ENOENT;
    running=s;copy_gpu=&s->gpu;
    struct drm_sched_job *base=*link;struct opengpu_sched_job *job=opengpu_sched_job_from_base(base);
    /* CPU test response only. Full-host qualification must supply actual
     * completion/drain observations through a separate verified receipt path. */
    if(!base->s_fence->finished.signaled)native_cpu_complete(s,base,error);
    *link=base->next;if(s->tail==base){s->tail=NULL;for(struct drm_sched_job *p=s->head;p;p=p->next)s->tail=p;}
    for(struct native_kernel_record *r=s->records;r;r=r->next)if(r->job==job){r->job=NULL;r->freed=true;}
    --s->count;opengpu_sched_free_job(&job->base);return 0;
}
static bool native_same_held(const struct native_kernel_held_receipt *a,
    const struct native_kernel_held_receipt *b,enum opengpu_tessellation_joint_report_kind kind)
{
    bool same_detail=kind==OPENGPU_TESSELLATION_JOINT_REPORT_GNZ3?
        !memcmp(a->gnz3,b->gnz3,sizeof(a->gnz3)):
        kind==OPENGPU_TESSELLATION_JOINT_REPORT_GNZ2?
        !memcmp(a->gnz2,b->gnz2,sizeof(a->gnz2)):!memcmp(a->gnx,b->gnx,sizeof(a->gnx));
    return a->record_index==b->record_index && a->command_id==b->command_id &&
        a->completion==b->completion && same_detail &&
        a->append_read_bytes==b->append_read_bytes && a->held_legacy_status==b->held_legacy_status &&
        a->held_status==b->held_status && a->held_irq==b->held_irq &&
        a->held_irq_asserted==b->held_irq_asserted;
}
int native_kernel_observe_retired(struct native_kernel_session *s,unsigned index,
    const struct native_kernel_observed_receipt *observation)
{
    struct native_kernel_record *r=native_session_record(s,index);
    bool companion_pending=false;
#ifdef OPENGPU_NATIVE_MMIO
    if(r && r->geometry_first){
        if(!native_mmio_companion_pending(s,r))return -EBUSY;
        companion_pending=true;
    }
#endif
    const u32 busy=GPU_UCMD_STATUS_COMPLETION|GPU_UCMD_STATUS_OVERFLOW|
        GPU_UCMD_STATUS_RESET_BUSY|GPU_UCMD_STATUS_RESET_REJECTED;
    if(!r || !r->job || !observation || !r->captured || !r->drained || r->verified || r->joint_source_cancel ||
        observation->held.record_index!=index || !native_same_held(&r->held,&observation->held,r->job->joint_report_kind) ||
        observation->external_drained!=(u32)!companion_pending || observation->retired_irq_asserted ||
        observation->retired_irq!=GPU_IRQ_ENABLE ||
        !(observation->retired_status&GPU_UCMD_STATUS_READY) || (observation->retired_status&busy) ||
        !!(observation->retired_status&GPU_UCMD_STATUS_VM_BUSY)!=companion_pending ||
        !r->hardware || !dma_fence_is_signaled(r->hardware) ||
        r->hardware->error!=native_kernel_expected_error(r) ||
        s->gpu.hw.native_pending_owner || r->job->base.s_fence->finished.signaled)return -EINVAL;
    /* The actual hardware drain has signaled the returned fence. This models
     * DRM's finished propagation, without releasing the job/owner or PTEs. */
    r->observed=*observation;r->verified=true;
    if(r->hardware->error)r->job->base.s_fence->finished.error=r->hardware->error;
    dma_fence_signal(&r->job->base.s_fence->finished);
    return 0;
}
int native_kernel_finish_observed(struct native_kernel_session *s,unsigned index)
{
    struct native_kernel_record *r=native_session_record(s,index);
    struct drm_sched_job **link;
    if(!r || !r->job || !r->verified || r->freed || !r->hardware ||
        !dma_fence_is_signaled(r->hardware) || r->hardware->error!=native_kernel_expected_error(r) ||
        r->job->base.s_fence->finished.error!=r->hardware->error || s->gpu.hw.wedged)return -EINVAL;
    for(struct native_kernel_record *other=s->records;other;other=other->next)
        if(!other->verified)return -EBUSY;
#ifdef OPENGPU_NATIVE_MMIO
    if(!native_mmio_state(&s->gpu)->cleanup_active || opengpu_hw_execution_busy(&s->gpu))return -EBUSY;
    if(r->companion_owner && (!r->companion_drained || !r->companion_hardware ||
        !dma_fence_is_signaled(r->companion_hardware) ||
        r->companion_hardware->error!=r->companion_error))return -EBUSY;
#endif
    link=&s->head;while(*link && *link!=&r->job->base)link=&(*link)->next;
    if(!*link)return -ENOENT;
    running=s;copy_gpu=&s->gpu;
#ifdef OPENGPU_NATIVE_MMIO
    if(r->companion_owner) {
        int error=opengpu_private_snapshot_retire(r->companion_owner);
        if(error)return error;
        r->companion_owner=NULL;
        dma_fence_put(r->companion_hardware);
        r->companion_hardware=NULL;
    }
#endif
    struct drm_sched_job *base=*link,*next=base->next;
    /* The MMIO transport blocks at each actual shootdown before this real
     * free_job path can release the corresponding backing. */
    opengpu_sched_free_job(base);
    if(s->gpu.hw.wedged)return -EIO; /* actual free_job quarantined its owner */
    *link=next;if(s->tail==base){s->tail=NULL;for(struct drm_sched_job *p=s->head;p;p=p->next)s->tail=p;}
    --s->count;r->job=NULL;r->freed=true;dma_fence_put(r->hardware);r->hardware=NULL;
    return 0;
}
int native_kernel_session_destroy(struct native_kernel_session *s)
{
    if(!s)return -EINVAL;
    if(s->head || s->hardware)return -EBUSY;
#ifdef OPENGPU_NATIVE_MMIO
    if(s->gpu.hw.native_mmio && native_mmio_state(&s->gpu)->exported &&
        (!native_mmio_state(&s->gpu)->cleanup_done || !s->context_destroyed))return -EBUSY;
#endif
    running=s;copy_gpu=&s->gpu;
    opengpu_joint_feedback_context_release(&s->context);
    if(s->alternate_context.id)opengpu_joint_feedback_context_release(&s->alternate_context);
    for(struct native_original *o=s->originals;o;o=o->next)
        if(o->refs!=(o->visible?1:0))return -EBUSY;
    int error=native_kernel_destroy_context_vms(s);
    if(error)return error;
    for(struct native_original *o=s->originals;o;o=o->next)if(o->visible)native_kernel_original_close(s,o->handle);
    dma_fence_put(s->context.last_fence);
    dma_fence_put(s->alternate_context.last_fence);
    for(unsigned i=0;i<OPENGPU_NATIVE_FIXTURE_SYNC_SLOTS;i++)dma_fence_put(s->sync[i].fence);
    dma_fence_put(s->registered_sync.fence);
    opengpu_admission_fini(&s->gpu);
#ifdef OPENGPU_NATIVE_MMIO
    native_mmio_release(s);
#endif
    assert(s->context.references==1);
    assert(s->alternate_context.references==(s->alternate_context.id ? 1 : 0));
    while(s->originals){struct native_original *o=s->originals;s->originals=o->next;free(o);}
    while(s->records){struct native_kernel_record *r=s->records;s->records=r->next;
        assert(!r->job && !r->hardware && !r->mmio_state);free(r);}
    free(s->profile);free(s);running=NULL;copy_gpu=NULL;return 0;
}
/* CPU unit fixture constants only; final active mode consumes actual probe. */
static void native_test_profile_words(struct native_kernel_profile_word words[96],
    struct native_kernel_profile_word regs[5])
{
    const struct native_kernel_profile_word auxiliary[]={{0,0x47550002},{0x60,
        GPU_CAP_UNIFIED_COMMANDS|GPU_CAP_PROTECTED_VM_STATE|GPU_CAP_COMPUTE_SCALAR_FPU|GPU_CAP_SHADER_CONFIG_INFO},
        {0x68,0x160},{0x320,1048576},{GPU_REG_SHADER_CONFIG,0x02020810}};
    memcpy(regs,auxiliary,sizeof(auxiliary));
    unsigned n=0;
#define BLOCK(base,...) do {const u32 v[]={__VA_ARGS__};for(unsigned i=0;i<sizeof(v)/sizeof(v[0]);i++)words[n++]=(struct native_kernel_profile_word){base+4*i,v[i]};}while(0)
    BLOCK(0x360,0x47435201,16,0x3ffff,2,16,8,128,128,0xffffffff,16384,16,8,0x10000000,32,131072,4);
    BLOCK(0x160,0x474e4303,8,0x474e4a01,0x08000200,0xc2100800,0x08000800,0xe4908000,0x8813d902);
    BLOCK(0x340,0x47434901,8,0x7f,14,12,4,0xffffffff,128);
    BLOCK(0x240,0x47515601,8,0x0b0a0908,0x47514f01,64,8,0x01001001,63);
    BLOCK(0x260,0x47464301,8,0x1003010c,0x47544601,512,0x04400408,69,255);
    BLOCK(0x280,0x47515001,8,0x0010040d,0x47504f01,64,0x00204008,0x8c88,63);
    BLOCK(0x3a0,0x47554301,16,1,0x7f,3,12,24,16384,1024,1024,256,64,0x0e00000b,0x1c00002b,0x1e00002b,31);
    BLOCK(0x4c0,0x47414201,8,8,0x7fff,0xf00001ff,15,7,0);
    BLOCK(0x4e0,0x474e5001,8,512,2048,2048,512,15,0);
    BLOCK(0x300,0x47534c01,8,31,32,1048576,0x04051918,0x320,0x138);
#undef BLOCK
    assert(n==96);
}
__attribute__((unused)) static void native_test_joint_geometry_profile_words(struct native_kernel_profile_word words[100],
    struct native_kernel_profile_word regs[5])
{
    struct native_kernel_profile_word base[96];
    native_test_profile_words(base,regs);
    unsigned n=0;
    for(unsigned i=0;i<96;++i)if(i<72 || i>=80)words[n++]=base[i];
    assert(n==88);
    words[2].value=0x8b67ff;
    words[16].value=0x474e4305;words[18].value=0x474e4a02;words[23].value=0x8813db02;
    const u32 geometry[]={0x47475301,8,0x1f,0x474e4a02,0x474e4603,0x474e5902,0xff840206,0x04001000};
    const u32 profile[]={0x474a5002,0x8038ff,0x08100207,0x8ce58b2c};
    for(unsigned i=0;i<8;++i)words[n++]=(struct native_kernel_profile_word){0x500+4*i,geometry[i]};
    for(unsigned i=0;i<4;++i)words[n++]=(struct native_kernel_profile_word){0x600+4*i,profile[i]};
    assert(n==100);
    regs[1].value|=GPU_CAP_NATIVE_PIXEL_FORMATS|(128u<<GPU_CAP_FRAGMENT_BATCH_SHIFT);
}
__attribute__((unused)) static void native_test_profile(void)
{
    struct native_kernel_profile_word words[96],regs[5];
    native_test_profile_words(words,regs);
    unsigned n=96;
    struct native_kernel_profile *p=native_kernel_profile_create(words,n,regs,5);
    assert(p);u64 value=0;struct opengpu_native_shader_layout layout;
    assert(!native_kernel_profile_query(p,OPENGPU_PARAM_DRIVER_FEATURES,&value) && value==OPENGPU_DRIVER_FEATURE_NATIVE_BINNED);
    assert(!native_kernel_profile_query(p,OPENGPU_PARAM_NATIVE_LAYOUT,&value) && opengpu_native_layout_decode(value,&layout));
    assert(layout.capacity==128 && layout.attributes==16 && layout.bindings==16 && layout.varyings==16 && layout.colors==4);
    for(unsigned i=0;i<8;i++){assert(!native_kernel_profile_query(p,OPENGPU_PARAM_NATIVE_CAPS_BASE+i,&value));assert(value==words[16+i].value);}
    value=0xfeed;assert(native_kernel_profile_query(p,0x108,&value)==-EINVAL && value==0xfeed);
    struct native_kernel_session *session=native_kernel_session_create_profile(17,p);
    assert(session && session->context.id==17 && session->gpu.hw.native_sources.capacity==128 && session->gpu.hw.native_sources.frame.words[7]==0x8813d902);
    assert(!native_kernel_profile_query(p,OPENGPU_PARAM_SHADER_CONFIG,&value) && value==0x02020810);
    native_kernel_profile_destroy(p);assert(!native_kernel_session_destroy(session));
    assert(!native_kernel_profile_create(words,95,regs,5));assert(!native_kernel_profile_create(words,96,regs,3));
    for(unsigned i=0;i<101;i++){
        struct native_kernel_profile_word *w=i<96?&words[i]:&regs[i-96];u32 saved=w->address;
        w->address=0x7fc;assert(!native_kernel_profile_create(words,96,regs,5));w->address=saved;
    }
    words[1].address=words[0].address;assert(!native_kernel_profile_create(words,96,regs,5));words[1].address=0x364;
    for(unsigned b=0;b<32;b++){
        words[2].value=0x3ffff^(1u<<b);assert(!native_kernel_profile_create(words,96,regs,5));
    }words[2].value=0x3ffff;
    for(unsigned b=0;b<32;b++){
        unsigned index=72; /* GAB first word; exact transport is mandatory. */
        u32 saved=words[index].value;words[index].value^=1u<<b;
        assert(!native_kernel_profile_create(words,96,regs,5));words[index].value=saved;
    }
}
#ifndef OPENGPU_NATIVE_SUBMIT_FIXTURE_MAIN
#define OPENGPU_NATIVE_SUBMIT_FIXTURE_MAIN main
#endif
struct native_test_record {
    u32 job[128],draw[512],state[128];
    struct drm_opengpu_native_draw_plan plan;
    struct opengpu_native_frame_encoding encoded;
    struct drm_opengpu_submit_native_binned submit;
};
static u32 test_next_handle;
static struct opengpu_native_frame_gem test_gem(struct native_kernel_session *s,u32 bytes)
{
    u32 h=++test_next_handle;assert(native_kernel_original_allocate(s,h,(bytes+4095u)&~4095u));
    return (struct opengpu_native_frame_gem){h,0,bytes};
}
static void test_record_context(struct native_kernel_session *s,struct native_test_record *r,
    u32 code,u32 defaults,u32 id)
{
    const struct opengpu_native_binned_host_caps caps={{0x474e4303,8,0x474e4a01,0x08000200,0xc2100800,0x08000800,0xe4908000,0x902}};
    struct opengpu_native_frame_request request={.caps=&caps,.width=4,.height=4,.samples=1,
        .color_mask=1,.context=id,.pass=8,.generation=9,.state_count=1,.scratch_stride=8192};
    memset(r,0,sizeof(*r));
    request.attachments[0].format=26;request.attachments[0].channel_mask=15;
    request.attachments[0].image=(struct opengpu_native_frame_image){.gem=test_gem(s,1024),.row_pitch=64,.store=1};
    request.primitives=test_gem(s,4096);request.directory=test_gem(s,64);request.pool[0]=test_gem(s,4096);
    for(unsigned e=0;e<4;e++)request.scratch[e]=test_gem(s,8192);
    assert(!opengpu_native_frame_encode(&request,&r->encoded));
    const u32 j[]={0x474e4a01,512,1,16,16,16,4,4},d[]={0x474e4401,2048,1,16,16,16,4,4};
    memcpy(r->job,j,sizeof(j));memcpy(r->draw,d,sizeof(d));
    r->job[17]=1;r->job[20]=2048;r->job[24]=id;r->job[25]=9;r->job[26]=8;
    r->draw[31]=1;r->draw[311]=3;r->draw[314]=id;r->draw[315]=9;r->draw[316]=8;
    r->draw[325]=1;r->draw[327]=2;r->draw[346]=1;
    r->state[0]=0x47465301;r->state[1]=512;r->state[2]=1;r->state[3]=4;
    r->state[4]=id;r->state[5]=8;r->state[6]=9;r->state[27]=1;r->state[28]=4;
    r->state[30]=1;r->state[31]=1;r->state[32]=1;r->state[36]=id;r->state[37]=9;
    r->state[38]=8;r->state[56]=1;r->state[93]=1;r->state[94]=1;
    r->plan.vertex_program=(struct drm_opengpu_native_program_view){.handle=code,.bytes=4};
    r->plan.fragment_program=r->plan.vertex_program;
    r->plan.vertex_uniforms.defaults=(struct drm_opengpu_compute_uniform_view){.handle=defaults,.offset=4,.bytes=16};
    r->plan.fragment_uniforms=r->plan.vertex_uniforms;
    struct opengpu_native_frame_gem vs=test_gem(s,4096);
    r->plan.vertex_scratch=(struct drm_opengpu_compute_uniform_view){.handle=vs.handle,.bytes=4096};
    r->submit=(struct drm_opengpu_submit_native_binned){.version=1,.context_id=id,.out_syncobj=2,
        .job=(uintptr_t)r->job,.frame=(uintptr_t)&r->encoded.frame,.draws=(uintptr_t)r->draw,.draws_bytes=sizeof(r->draw),
        .states=(uintptr_t)r->state,.states_bytes=sizeof(r->state),.plans=(uintptr_t)&r->plan,.plan_count=1,
        .plan_stride=sizeof(r->plan),.resources=(uintptr_t)r->encoded.resources,
        .resource_count=r->encoded.resource_count,.resource_stride=sizeof(r->encoded.resources[0]),.fence_seqno=0xfeed};
}
static void test_record_init(struct native_kernel_session *s,struct native_test_record *r,u32 code,u32 defaults)
{test_record_context(s,r,code,defaults,s->context.id);}
static unsigned test_observations;
static void test_observe(void *record,u32 h,u64 offset,u32 bytes,const void *data)
{assert(record==&test_observations && h && bytes && data);(void)offset;++test_observations;}
static u32 test_context_read_va(struct opengpu_render_context *context,u32 va)
{
    const struct opengpu_buffer *l1=vm_live_l1(&context->vm,va/MMU_SUPERPAGE_SIZE);assert(l1);
    u32 leaf=((u32 *)l1->cpu)[(va%MMU_SUPERPAGE_SIZE)/4096];assert(leaf&2u);
    u64 pa=((u64)(leaf>>10)<<12)+(va&4095);
    for(struct fixture_buffer_record *b=fixture_buffers;b;b=b->next)if(pa>=b->dma && pa+4<=b->dma+b->size){
        const u8 *p=(const u8 *)b->cpu+(pa-b->dma);return (u32)p[0]|((u32)p[1]<<8)|((u32)p[2]<<16)|((u32)p[3]<<24);
    }assert(0);return 0;
}
static u32 test_read_va(struct native_kernel_session *s,u32 va)
{return test_context_read_va(&s->context,va);}
static u32 test_default_word(struct native_kernel_session *s,unsigned index)
{
    struct opengpu_sched_job *job=native_record(s,index);u32 va;assert(job);
    assert(!opengpu_private_snapshot_native_job_address(job->native_owner,job->native_job_segment,&va));
    struct opengpu_render_context *context=job->context;
    u32 draws=test_context_read_va(context,va+16*4),root=test_context_read_va(context,draws+507*4);
    u32 table=test_context_read_va(context,root+13*4);
    return test_context_read_va(context,test_context_read_va(context,table+8*4));
}
static struct opengpu_sched_job *test_ordinary_queue(struct native_kernel_session *s,
    struct opengpu_render_context *context)
{
    struct opengpu_sched_job *job=calloc(1,sizeof(*job));assert(job);
    job->gpu=&s->gpu;job->type=0;
    mutex_lock(&s->render.lock);
    assert(!opengpu_sched_job_submit(&s->render,&s->file,context,job,0,NULL,NULL,0,NULL));
    mutex_unlock(&s->render.lock);return job;
}
static unsigned test_ordinary_retire_progress;
static void test_retire_prior_ordinary(struct native_kernel_session *s)
{
    assert(s->gpu.compute.admission_lock.held && !s->gpu.hw.submit_lock.held &&
        !s->gpu.hw.fence_lock && s->gpu.compute.ordinary_pending==1 && !s->gpu.mmu.snapshot_leases);
    assert(native_record(s,0)->type!=OPENGPU_SCHED_NATIVE_BINNED);
    s->progress=NULL;++test_ordinary_retire_progress;
    assert(!native_kernel_retire(s,0,0));
}
#ifndef OPENGPU_NATIVE_MMIO
static void test_geometry_async_dispatch(struct native_kernel_session *s)
{
    struct opengpu_tessellation_joint_completion legacy={0};
    struct opengpu_tessellation_joint_geometry_completion geometry={0};
    struct opengpu_sched_job job={.gpu=&s->gpu,.context=&s->context,
        .native_owner=(struct opengpu_private_snapshot *)&s->context,.native_job_segment=123,
        .joint_report_kind=OPENGPU_TESSELLATION_JOINT_REPORT_GNZ3,
        .joint_report=&legacy,.joint_geometry_report=&geometry};
    struct dma_fence *fence;

    geometry_expected_owner=&s->context;geometry_expected_segment=123;geometry_expected_report=&geometry;
    fence=opengpu_protected_tessellation_job_run(&job);
    assert(IS_ERR(fence) && PTR_ERR(fence)==-EINVAL && !geometry_async_calls);
    job.joint_report=NULL;job.joint_report_kind=OPENGPU_TESSELLATION_JOINT_REPORT_GNZ2;
    fence=opengpu_protected_tessellation_job_run(&job);
    assert(IS_ERR(fence) && PTR_ERR(fence)==-EINVAL && !geometry_async_calls);
    job.joint_report_kind=OPENGPU_TESSELLATION_JOINT_REPORT_NONE;
    fence=opengpu_protected_tessellation_job_run(&job);
    assert(IS_ERR(fence) && PTR_ERR(fence)==-EINVAL && !geometry_async_calls);
    job.joint_report_kind=OPENGPU_TESSELLATION_JOINT_REPORT_GNZ3;
    fence=opengpu_protected_tessellation_job_run(&job);
    assert(!IS_ERR(fence) && fence && geometry_async_calls==1 && running->hardware==fence);
    running->hardware=NULL;dma_fence_put(fence);
    geometry_expected_owner=NULL;geometry_expected_segment=0;geometry_expected_report=NULL;
}
#endif

#include "opengpu_joint_drm_inputs.inc"
static void test_joint_geometry_submit(void)
{
    _Static_assert(sizeof(struct drm_opengpu_submit_tessellation_joint_geometry) == 168, "geometry ioctl size");
    _Static_assert(offsetof(struct drm_opengpu_submit_tessellation_joint_geometry, feedback_id) == 160,
        "geometry v1 prefix size");
    _Static_assert(offsetof(struct drm_opengpu_submit_tessellation_joint_geometry, geometry_plans) == 152,
        "geometry plans pointer offset");
    _Static_assert(sizeof(struct opengpu_joint_geometry_plan) == 1568, "geometry plan size");
    _Static_assert(offsetof(struct opengpu_joint_geometry_plan, gng) == 280, "unbound GNG offset");
    _Static_assert(sizeof(struct drm_opengpu_joint_feedback) == 80, "feedback ioctl size");
    _Static_assert(sizeof(struct drm_opengpu_joint_feedback_layout) == 376, "feedback layout size");
    for(u32 domain=0;domain<3;++domain) {
        struct native_kernel_session *s=native_kernel_session_create(7);assert(s);
        test_next_handle=0;
        u32 code=test_gem(s,4096).handle,defaults=test_gem(s,4096).handle;
        word(original_handle(s,code)->gem.vaddr,0,0x30500073);
        word(original_handle(s,defaults)->gem.vaddr,4,0x11223344);
        struct joint_geometry_drm_inputs inputs;
        joint_geometry_drm_inputs_init(s,&inputs,s->context.id,domain,code,defaults);
        assert(native_kernel_submit_joint_geometry(s,(void *)(uintptr_t)1,NULL,NULL)==-EOPNOTSUPP);
        s->joint_geometry_profile=inputs.profile;s->context.vm.reserve_joint_lds=true;
        struct drm_opengpu_submit_tessellation_joint_geometry *request=&inputs.request;
        assert(native_kernel_submit_joint(s,&request->joint,NULL,NULL)==-EOPNOTSUPP);
        request->joint.flags=1;
        assert(native_kernel_submit_joint_geometry(s,request,NULL,NULL)==-EOPNOTSUPP && !s->head);
        request->joint.flags=0;
        request->geometry_plans=0;
        assert(native_kernel_submit_joint_geometry(s,request,NULL,NULL)==-EINVAL);
        request->geometry_plans=(uintptr_t)&inputs.geometry;
        inputs.geometry.reserved0=1;
        assert(native_kernel_submit_joint_geometry(s,request,NULL,NULL)==-EINVAL);
        inputs.geometry.reserved0=0;

        u32 gs_handle=test_gem(s,4096).handle;
        struct native_original *gs=original_handle(s,gs_handle);
        const u8 *gs_code=original_handle(s,inputs.geometry.program.handle)->gem.vaddr;
        memcpy(gs->gem.vaddr,gs_code+inputs.geometry.program.offset,inputs.geometry.program.bytes);
        inputs.geometry.program.handle=gs_handle;inputs.geometry.program.offset=0;
        gs->resv.write=calloc(1,sizeof(*gs->resv.write));
        assert(gs->resv.write);
        gs->resv.write->refs=1;
        request->joint.out_syncobj=1;
        assert(native_kernel_submit_joint_geometry(s,request,NULL,NULL)==-ETIMEDOUT &&
            !s->sync[1].fence && gs->refs==1 && request->joint.fence_seqno==0xfeed);
        gs->resv.write->signaled=true;
        s->submit_error=-ENOMEM;
        assert(native_kernel_submit_joint_geometry(s,request,NULL,NULL)==-ENOMEM &&
            !s->sync[1].fence && gs->refs==1 && !s->gpu.mmu.snapshot_leases && request->joint.fence_seqno==0xfeed);
        s->submit_error=0;

        if(domain==2) {
            inputs.base.state[OPENGPU_TYPED_FRAGMENT_STATE_FRAGMENT_VERSION_WORD]=10;
            assert(native_kernel_submit_joint_geometry(s,request,NULL,NULL)==-EINVAL);
            s->joint_geometry_profile.version=OPENGPU_JOINT_GEOMETRY_PROFILE_PIXEL_MASK_VERSION;
            s->joint_geometry_profile.geometry_pixel_mask=true;
        }
        if(domain==1){
            s->gpu.hw.native_sources.uniform_bounds=true;
            request->joint.flags=5;
            assert(native_kernel_submit_joint_geometry(s,request,NULL,NULL)==-EOPNOTSUPP && !s->head);
            s->gpu.hw.native_sources.vertex_bounds=true;
            inputs.geometry.uniforms.active_mask=1;
            inputs.geometry.uniforms.blocks[0]=(struct drm_opengpu_compute_uniform_view){.handle=defaults,.offset=256,.bytes=16};
        }
        assert(!native_kernel_submit_joint_geometry(s,&inputs.request,NULL,NULL));
        assert(request->joint.fence_seqno!=0xfeed && s->sync[1].fence && gs->refs==2);
        assert(!native_kernel_original_close(s,gs_handle) && gs->refs==1);
        struct opengpu_sched_job *job=native_record(s,0);
        assert(job && job->type==OPENGPU_SCHED_PROTECTED_TESSELLATION &&
            job->joint_report_kind==OPENGPU_TESSELLATION_JOINT_REPORT_GNZ3 &&
            job->joint_geometry_report && !job->joint_report);
        assert(opengpu_private_snapshot_vertex_bounds(job->native_owner)==(domain==1));
        assert(inputs.base.draw[327]==2 && inputs.base.draw[326]==1);
        assert(!native_kernel_run(s,0));
        assert(!native_kernel_retire(s,0,0));
        assert(!gs->refs);
        assert(!native_kernel_session_destroy(s));
    }
}

static void test_joint_geometry_texture_submit(bool bounded)
{
    struct native_kernel_session *session=native_kernel_session_create(7);
    struct joint_geometry_drm_inputs inputs;
    struct drm_opengpu_joint_texture_binding bindings[96];
    struct drm_opengpu_joint_texture_bindings list={.bindings=(uintptr_t)bindings,.count=96};
    struct joint_texture_capture *captured=NULL;
    struct drm_opengpu_submit_tessellation_joint_geometry *request=&inputs.request;
    u32 code,defaults,texels,table,entry,texture_root;

    assert(session);test_next_handle=0;
    code=test_gem(session,4096).handle;defaults=test_gem(session,4096).handle;texels=test_gem(session,4096).handle;
    word(original_handle(session,code)->gem.vaddr,0,OPENGPU_SHADER_CEASE);
    joint_geometry_drm_inputs_init(session,&inputs,session->context.id,0,code,defaults);
    _Static_assert(offsetof(struct drm_opengpu_submit_tessellation_joint_geometry,feedback_id)==160 &&
        offsetof(struct drm_opengpu_submit_tessellation_joint_geometry,feedback_flags)==164,
        "checked texture tail replaces the versioned feedback tail");
    for(u32 i=0;i<96;++i) {
        bindings[i]=(struct drm_opengpu_joint_texture_binding){
            .stage=i/16,.unit=i%16,
            .texels={.handle=texels,.offset=64,.bytes=256},
            .view={.format=OPENGPU_TEXTURE_FORMAT_RGBA8,.width=4,.height=4,.depth=1,.layers=1,.level_count=1,
                .levels={{.row_pitch=16,.width=4,.height=4,.depth=1,.layers=1,.block_bytes=4}}},
        };
    }
    assert(!joint_capture_textures((uintptr_t)&list,false,false,&captured) && captured->count==96);
    for(u32 stage=0;stage<6;++stage)
        assert(captured->source.maps[stage].active_mask==0xffff && captured->source.maps[stage].units[15]==15);
    kvfree(captured);captured=NULL;
    list.count=97;
    assert(joint_capture_textures((uintptr_t)&list,false,false,&captured)==-EINVAL && !captured);
    list.count=2;bindings[1].unit=0;
    assert(joint_capture_textures((uintptr_t)&list,false,false,&captured)==-EINVAL && !captured);
    list.count=1;bindings[0].stage=4;bindings[0].unit=95;
    bindings[0].view.target = OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_2D_MS;
    bindings[0].view.levels[0].samples = 2;
    bindings[0].view.levels[0].row_pitch = 32;
    assert(joint_capture_textures((uintptr_t)&list,false,false,&captured)==-EOPNOTSUPP && !captured);
    assert(!joint_capture_textures((uintptr_t)&list,false,true,&captured) && captured->count==1);
    assert(captured->levels[0][0].samples == 2 && !captured->levels[0][0].sample_pitch);
    kvfree(captured);captured=NULL;
    bindings[0].view.target = OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_2D;
    bindings[0].view.levels[0].pad = 0;
    bindings[0].view.levels[0].row_pitch = 16;

    request->joint.version=OPENGPU_TESS_JOINT_GEOMETRY_TEXTURE_VERSION;
    request->feedback_id=1;
    request->joint.out_syncobj=1;
    session->joint_geometry_profile=inputs.profile;
    session->context.vm.reserve_joint_lds=true;
    assert(native_kernel_submit_joint_geometry(session,request,NULL,NULL)==-EOPNOTSUPP);
    const u64 list_pointer = (uintptr_t)&list;
    request->feedback_id = (u32)list_pointer;
    request->feedback_flags = (u32)(list_pointer >> 32);
    session->joint_geometry_profile.version=OPENGPU_JOINT_GEOMETRY_PROFILE_CHECKED_TEXTURE_VERSION;
    session->joint_geometry_profile.geometry_pixel_mask=true;
    session->joint_geometry_profile.transform_feedback=true;
    session->joint_geometry_profile.checked_textures=true;
    struct native_original *image=original_handle(session,texels);
    image->resv.write=calloc(1,sizeof(*image->resv.write));assert(image->resv.write);
    image->resv.write->refs=1;
    assert(native_kernel_submit_joint_geometry(session,request,NULL,NULL)==-ETIMEDOUT);
    assert(!session->count && image->refs==1 && !session->sync[1].fence && request->joint.fence_seqno==0xfeed);
    image->resv.write->signaled=true;
    struct drm_opengpu_joint_texture_binding_v2 colored = {
        .binding = bindings[0], .border_float = {0x3f400000u}, .border_int = {263},
    };
    colored.binding.view.wrap_s = OPENGPU_TEXTURE_SAMPLER_WRAP_CLAMP_TO_BORDER;
    list.bindings = (uintptr_t)&colored;
    list.version = OPENGPU_JOINT_TEXTURE_BINDINGS_BORDER_VERSION;
    assert(joint_capture_textures((uintptr_t)&list,false,false,&captured)==-EINVAL && !captured);
    colored.border_flags = OPENGPU_JOINT_TEXTURE_HAS_BORDER_COLOR;
    colored.pad = 1;
    assert(joint_capture_textures((uintptr_t)&list,false,false,&captured)==-EINVAL && !captured);
    colored.pad = 0;
    colored.binding.view.target = OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_2D_MS;
    assert(joint_capture_textures((uintptr_t)&list,false,false,&captured)==-EINVAL && !captured);
    colored.binding.view.target = OPENGPU_TEXTURE_IMAGE_LEVEL_TARGET_2D;
    colored.binding.view.format = OPENGPU_TEXTURE_FORMAT_COMPRESSED_SRGB8_ALPHA8_ASTC_5x4_KHR;
    colored.binding.view.width = colored.binding.view.levels[0].width = 9;
    colored.binding.view.height = colored.binding.view.levels[0].height = 5;
    colored.binding.view.levels[0].row_pitch = 32;
    colored.binding.view.levels[0].block_bytes = 16;
    colored.binding.texels.bytes = 64;
    word(image->gem.vaddr, 64, 0x12345678u);
    word(image->gem.vaddr, 112, 0x89abcdefu);
    assert(native_kernel_submit_joint_geometry(session,request,NULL,NULL)==-EOPNOTSUPP);
    assert(!session->count && image->refs == 1 && !session->sync[1].fence);
    session->gpu.hw.native_compressed_texture_formats = true;
    colored.binding.texels.bytes--;
    assert(native_kernel_submit_joint_geometry(session,request,NULL,NULL)==-EINVAL);
    assert(!session->count && image->refs == 1 && !session->sync[1].fence);
    colored.binding.texels.bytes++;
    if(bounded) {
        request->joint.flags = OPENGPU_GRAPHICS_TEXEL_FETCH_BOUNDS;
        assert(native_kernel_submit_joint_geometry(session,request,NULL,NULL)==-EOPNOTSUPP);
        assert(!session->count && image->refs==1 && !session->sync[1].fence);
        session->gpu.hw.native_sources.texel_fetch_bounds=true;
    }
    assert(!native_kernel_submit_joint_geometry(session,request,NULL,NULL));
    assert(session->count==1 && image->refs==2 && session->sync[1].fence && request->joint.fence_seqno!=0xfeed);
    const struct opengpu_sched_job *job=native_record(session,0);
    assert(job && job->native_owner->joint_geometry_request.requires_checked_textures);
    table=test_read_va(session,job->native_owner->joint_geometry_request.job_base+37*4);
    entry=table+64+4*opengpu_six_stage_texture_attachment_word(4);
    texture_root=test_read_va(session,entry);
    const u32 marker=bounded ? 0x80u : 0u;
    assert(test_read_va(session,table)==0x47474102 && test_read_va(session,texture_root)==(0x47585202u|marker));
    assert(test_read_va(session,texture_root+8)==(1u|marker));
    assert(opengpu_private_snapshot_texel_fetch_bounds(job->native_owner)==bounded);
    assert(test_read_va(session,entry+4)==1 && test_read_va(session,entry+8)==95);
    u32 sampler = test_read_va(session, texture_root + 4 * OPENGPU_SIX_STAGE_TEXTURE_ROOT_SAMPLERSBASE_WORD);
    assert(test_read_va(session, texture_root + 4 * OPENGPU_SIX_STAGE_TEXTURE_ROOT_SAMPLERSLIMIT_WORD) == sampler + 128);
    assert(test_read_va(session, sampler) == OPENGPU_TEXTURE_SAMPLER_COLOR_MAGIC);
    assert(test_read_va(session, sampler + 4 * OPENGPU_TEXTURE_SAMPLER_BORDERFLOAT_R_WORD) == 0x3f400000u);
    assert(test_read_va(session, sampler + 4 * OPENGPU_TEXTURE_SAMPLER_BORDERINT_R_WORD) == 263);
    const u32 image_view = test_read_va(session, texture_root + 4 * OPENGPU_SIX_STAGE_TEXTURE_ROOT_IMAGESBASE_WORD);
    const u32 level = test_read_va(session, image_view + 4 * OPENGPU_TEXTURE_IMAGE_BINDING_LEVELSBASE_WORD);
    assert(test_read_va(session, image_view + 4 * OPENGPU_TEXTURE_IMAGE_BINDING_FORMAT_WORD) ==
        OPENGPU_TEXTURE_FORMAT_COMPRESSED_SRGB8_ALPHA8_ASTC_5x4_KHR);
    assert(test_read_va(session, level + 4 * OPENGPU_TEXTURE_IMAGE_LEVEL_VIEW_BLOCKWIDTH_WORD) == 5);
    assert(test_read_va(session, level + 4 * OPENGPU_TEXTURE_IMAGE_LEVEL_VIEW_BLOCKHEIGHT_WORD) == 4);
    const u32 base = test_read_va(session, level + 4 * OPENGPU_TEXTURE_IMAGE_LEVEL_VIEW_BASE_WORD);
    assert(test_read_va(session, base) == 0x12345678u && test_read_va(session, base + 48) == 0x89abcdefu);
    assert(!native_kernel_original_close(session,texels) && image->refs==1);
    assert(!native_kernel_retire(session,0,-ECANCELED));
    assert(!image->refs && !session->gpu.mmu.snapshot_leases && !session->context.vm.reservations);
    assert(!native_kernel_session_destroy(session));
    puts("checked texture ioctl: combined96, compressed ASTC footprint, border color, producer wait and retirement PASS (C only)");
}

static void test_reused_native_handle(void)
{
    struct native_kernel_session *s=native_kernel_session_create(7);
    assert(s && !native_kernel_session_add_context(s,8));
    u32 code=test_gem(s,4096).handle,defaults=test_gem(s,4096).handle;
    struct native_original *old=original_handle(s,defaults);
    struct native_test_record a,b;
    word(original_handle(s,code)->gem.vaddr,0,0x30500073u);
    word(old->gem.vaddr,4,0x11223344u);
    test_record_init(s,&a,code,defaults);
    test_record_context(s,&b,code,defaults,8);
    assert(!native_kernel_submit(s,&a.submit,NULL,NULL) && old->refs==2);
    assert(!native_kernel_original_allocate(s,defaults,4096));
    assert(!native_kernel_original_close(s,defaults) && old->refs==1);
    assert(native_kernel_submit(s,&b.submit,NULL,NULL)==-ENOENT);
    assert(s->count==1 && b.submit.fence_seqno==0xfeed && s->alternate_context.references==1);
    assert(native_kernel_original_allocate(s,defaults,4096));
    struct native_original *newer=original_handle(s,defaults);
    assert(newer!=old && newer->backing.dma!=old->backing.dma);
    word(newer->gem.vaddr,4,0x55667788u);
    b.state[4]=s->context.id;
    assert(native_kernel_submit(s,&b.submit,NULL,NULL)==-EINVAL && newer->refs==1 && s->count==1);
    b.state[4]=s->alternate_context.id;
    assert(!native_kernel_submit(s,&b.submit,NULL,NULL));
    assert(native_record(s,0)->context==&s->context && native_record(s,1)->context==&s->alternate_context);
    assert(!native_kernel_original_close(s,defaults) && old->refs==1 && newer->refs==1);
    assert(test_default_word(s,0)==0x11223344u && test_default_word(s,1)==0x55667788u);
    assert(!native_kernel_retire(s,1,-ECANCELED));
    assert(!newer->refs && old->refs==1 && test_default_word(s,0)==0x11223344u);
    assert(!native_kernel_retire(s,0,0) && !old->refs);
    assert(!native_kernel_session_destroy(s) && !live_allocations && !fixture_buffers);
}

static void test_rejected_native_quarantine(void)
{
    struct native_kernel_session *s=native_kernel_session_create(7);
    assert(s);
    u32 code=test_gem(s,4096).handle,defaults=test_gem(s,4096).handle;
    word(original_handle(s,code)->gem.vaddr,0,0x30500073u);
    word(original_handle(s,defaults)->gem.vaddr,4,0x11223344u);
    struct native_test_record draw;
    test_record_init(s,&draw,code,defaults);
    /* Submission fails after publication, then the idle wait fails during
     * rollback. No scheduler job or output fence owns the original lookups. */
    s->submit_error=-ENOMEM;
    s->submit_revoke_error=-ETIMEDOUT;
    assert(native_kernel_submit(s,&draw.submit,NULL,NULL)==-ETIMEDOUT);
    struct opengpu_sched_job *q=s->submission_allocation;
    assert(q && q->native_owner && s->gpu.hw.wedged && s->context.references==2);
    assert(!s->head && !q->objects && !q->retirement_fence && draw.submit.fence_seqno==0xfeed);
    /* VS and FS share code and defaults. Each original, including the
     * vertex scratch and every frame backing, must be retained once. */
    assert(q->native_quarantine_refs && q->native_quarantine_refcount==draw.submit.resource_count+3);
    struct native_reference *retained=q->native_quarantine_refs;
    for(u32 i=0;i<q->native_quarantine_refcount;++i){
        struct native_original *o=original_object(retained[i].object);
        assert(o->handle==retained[i].handle && o->refs==2 && !o->resv.locked);
        assert(!native_kernel_original_close(s,o->handle) && o->refs==1);
    }
    assert(native_kernel_session_destroy(s)==-EBUSY);
    /* Fixture-only recovery. A second failed revoke still pins every GEM.
     * Release them only after the real VM revoke path succeeds. */
    s->submit_error=s->submit_revoke_error=idle_error=0;
    s->gpu.hw.wedged=false;
    asid_flush_failures=1;
    assert(opengpu_private_snapshot_retire(q->native_owner)==-EIO && s->gpu.hw.wedged);
    assert(s->context.references==2);
    for(u32 i=0;i<q->native_quarantine_refcount;++i)
        assert(original_object(retained[i].object)->refs==1);
    s->gpu.hw.wedged=false;
    assert(!opengpu_private_snapshot_retire(q->native_owner));
    for(u32 i=0;i<q->native_quarantine_refcount;++i)
        drm_gem_object_put(retained[i].object);
    kvfree(retained);
    kfree(q);
    assert(s->context.references==1 && !s->gpu.mmu.snapshot_leases);
    assert(!native_kernel_session_destroy(s) && !live_allocations && !fixture_buffers);
}

static void test_native_fragment_images(void)
{
    struct native_kernel_profile_word words[96],regs[5];
    native_test_profile_words(words,regs);
    for(unsigned i=0;i<96;i++)if(words[i].address==0x4f8)words[i].value=31;
    struct native_kernel_profile *p=native_kernel_profile_create(words,96,regs,5);
    u64 value=0;
    assert(p && !native_kernel_profile_query(p,OPENGPU_PARAM_NATIVE_FRAGMENT_IMAGES,&value) && value==1);
    struct native_kernel_session *s=native_kernel_session_create_profile(7,p);
    native_kernel_profile_destroy(p);
    assert(s && s->gpu.hw.native_sources.fragment_buffers);
    test_next_handle=0;
    u32 code=test_gem(s,4096).handle,defaults=test_gem(s,4096).handle;
    u32 src=test_gem(s,8192).handle,dst=test_gem(s,4096).handle;
    word(original_handle(s,code)->gem.vaddr,0,0x30500073);
    /* Set both coordinate pairs and load a four-component image result. */
    const u32 fs[]={0x010072d7,0x5e003157,0x2221002b,0x2221102b,0x262101ab,0x2e00322b,0x30500073};
    for(unsigned i=0;i<sizeof(fs)/4;i++)word(original_handle(s,code)->gem.vaddr,64+4*i,fs[i]);
    struct native_test_record r;
    test_record_init(s,&r,code,defaults);
    struct drm_opengpu_native_fragment_resources res={0};
    r.submit.version=7;
    r.submit.reserved[1]=(uintptr_t)&res;
    /* Empty v7, including an otherwise valid SSBO-only v5 record. */
    assert(native_kernel_submit(s,&r.submit,NULL,NULL)==-EINVAL);
    res.buffers.readable=1;
    res.buffers.storage[0]=(struct drm_opengpu_compute_uniform_view){.handle=src,.bytes=64};
    assert(native_kernel_submit(s,&r.submit,NULL,NULL)==-EINVAL);
    memset(&res,0,sizeof(res));
    struct drm_opengpu_compute_image_view *v=&res.images[3];
    const struct drm_opengpu_compute_image_view valid={
        .slot=src,.flags=OPENGPU_COMPUTE_IMAGE_READ,.offset=4092,.row_pitch=64,
        .width=2,.height=2,.depth=1,.layers=1,.storage_format=14,.image_format=14};
    *v=valid;
    r.plan.fragment_program=(struct drm_opengpu_native_program_view){.handle=code,.offset=64,.bytes=sizeof(fs)};
    s->gpu.hw.native_sources.fragment_buffers=false;
    assert(native_kernel_submit(s,&r.submit,NULL,NULL)==-EOPNOTSUPP);
    s->gpu.hw.native_sources.fragment_buffers=true;
    r.state[12]=1;
    assert(native_kernel_submit(s,&r.submit,NULL,NULL)==-EINVAL);
    r.state[12]=0;
    res.images[0].pad=1;
    assert(native_kernel_submit(s,&r.submit,NULL,NULL)==-EINVAL);
    res.images[0].pad=0;
    v->slot=0xffff;
    assert(native_kernel_submit(s,&r.submit,NULL,NULL)==-ENOENT);
#define BAD_IMAGE(field,val) do { *v=valid; v->field=(val); \
    assert(native_kernel_submit(s,&r.submit,NULL,NULL)==-EINVAL); } while(0)
    BAD_IMAGE(offset,1ULL<<32);
    BAD_IMAGE(offset,8121);
    BAD_IMAGE(row_pitch,7);
    BAD_IMAGE(layer_pitch,64);
    BAD_IMAGE(level,16);
    BAD_IMAGE(storage_format,0xffff);
    BAD_IMAGE(image_format,0xffff);
    BAD_IMAGE(flags,0);
    BAD_IMAGE(flags,OPENGPU_COMPUTE_IMAGE_WRITE);
    BAD_IMAGE(flags,OPENGPU_COMPUTE_IMAGE_READ|16);
    BAD_IMAGE(pad,1);
#undef BAD_IMAGE
    /* Dynamic image operations still require a compatible per-state grant.
     * All typed load/store validation survives loss of the atomic service. */
    *v=valid;
    v->flags|=OPENGPU_COMPUTE_IMAGE_WRITE;
    word(original_handle(s,code)->gem.vaddr,64+4*4,0x2221202b);
    word(original_handle(s,code)->gem.vaddr,64+4*5,0x5e2111ab);
    const u32 features=s->gpu.hw.compute_resource_flags;
    s->gpu.hw.compute_resource_flags &= ~OPENGPU_COMPUTE_RESOURCE_IMAGE_ATOMICS;
    assert(native_kernel_submit(s,&r.submit,NULL,NULL)==-EINVAL);
    s->gpu.hw.compute_resource_flags = features;
    v->image_format=v->storage_format=OPENGPU_TEXTURE_FORMAT_RGBA32UI;
    assert(native_kernel_submit(s,&r.submit,NULL,NULL)==-EINVAL);
    word(original_handle(s,code)->gem.vaddr,64+4*4,fs[4]);
    word(original_handle(s,code)->gem.vaddr,64+4*5,fs[5]);
    *v=valid;
    res.images[1]=valid;
    res.images[1].flags=OPENGPU_COMPUTE_IMAGE_WRITE;
    res.images[1].offset=4164; /* Abutting byte ranges, shared last cache line. */
    assert(native_kernel_submit(s,&r.submit,NULL,NULL)==-EINVAL);
    res.images[1].slot=code;res.images[1].offset=4;
    assert(native_kernel_submit(s,&r.submit,NULL,NULL)==-EINVAL);
    res.images[1].slot=dst;res.images[1].offset=256;
    res.images[1].flags|=OPENGPU_COMPUTE_IMAGE_LAYERED;
    res.images[1].target=1;res.images[1].layers=2;res.images[1].layer_pitch=128;
    assert(!s->count && r.submit.fence_seqno==0xfeed && !s->sync[r.submit.out_syncobj].fence);
    word(original_handle(s,src)->gem.vaddr,4160,0x12345678);
    word(original_handle(s,dst)->gem.vaddr,452,0x87654321);
    assert(!native_kernel_submit(s,&r.submit,NULL,NULL));
    assert(s->count==1 && r.submit.fence_seqno!=0xfeed && s->sync[r.submit.out_syncobj].fence);
    assert(original_handle(s,src)->resv.read && original_handle(s,dst)->resv.write);
    memset(&res,0,sizeof(res));
    assert(!native_kernel_original_close(s,src) && !native_kernel_original_close(s,dst));
    assert(native_kernel_original_refcount(s,src)==1 && native_kernel_original_refcount(s,dst)==1);
    struct opengpu_sched_job *job=native_record(s,0);
    u32 va;
    assert(!opengpu_private_snapshot_native_job_address(job->native_owner,job->native_job_segment,&va));
    u32 frame=test_read_va(s,va+21*4),state=test_read_va(s,frame+292*4);
    u32 root=test_read_va(s,state+14*4),table=test_read_va(s,root+8*4);
    assert(test_read_va(s,state+13*4)==1 && test_read_va(s,root)==0x47495201);
    assert(test_read_va(s,root+7*4)==1 && test_read_va(s,root+9*4)==table+1024);
    for(unsigned i=10;i<16;i++)assert(!test_read_va(s,root+i*4));
    for(unsigned i=0;i<4;i++){
        u32 unit=table+256*i;
        const u32 header[]={0x47495501,256,1,7,8,9,i};
        for(unsigned j=0;j<7;j++)assert(test_read_va(s,unit+4*j)==header[j]);
        if(!(i&1)){
            for(unsigned j=7;j<64;j++)assert(!test_read_va(s,unit+4*j));
            continue;
        }
        assert(test_read_va(s,unit+9*4)==2 && test_read_va(s,unit+10*4)==(i==3));
        assert(test_read_va(s,unit+11*4)==(i==1));
        const u32 base=test_read_va(s,unit+25*4);
        assert(test_read_va(s,unit+22*4)==(base&~63u));
        assert(test_read_va(s,unit+23*4)==((base+(i==3?72:200)+63)&~63u));
        assert(test_read_va(s,base+(i==3?68:196))==(i==3?0x12345678u:0x87654321u));
        const struct opengpu_buffer *l1=vm_live_l1(&s->context.vm,base/MMU_SUPERPAGE_SIZE);
        u32 leaf=((u32 *)l1->cpu)[(base%MMU_SUPERPAGE_SIZE)/4096];
        assert((leaf&14u)==(i==3?2u:6u));
    }
    assert(!native_kernel_run(s,0) && !native_kernel_retire(s,0,0));
    assert(!native_kernel_original_refcount(s,src) && !native_kernel_original_refcount(s,dst));
    assert(!native_kernel_session_destroy(s) && !live_allocations && !fixture_buffers);
    test_next_handle=0;
}

static void test_native_fragment_submit(void)
{
    struct native_kernel_profile_word words[96],regs[5];
    native_test_profile_words(words,regs);
    for(unsigned i=0;i<96;i++)if(words[i].address==0x4f8)words[i].value=31;
    struct native_kernel_profile *p=native_kernel_profile_create(words,96,regs,5);
    u64 value=0;
    assert(p && !native_kernel_profile_query(p,OPENGPU_PARAM_NATIVE_FRAGMENT_BUFFERS,&value) && value==1);
    struct native_kernel_session *s=native_kernel_session_create_profile(7,p);
    native_kernel_profile_destroy(p);
    assert(s && s->gpu.hw.native_sources.fragment_buffers);
    test_next_handle=0;
    u32 code=test_gem(s,4096).handle,defaults=test_gem(s,4096).handle;
    u32 data=test_gem(s,8192).handle,input=test_gem(s,4096).handle,counter=test_gem(s,4096).handle;
    struct native_original *write=original_handle(s,data),*read=original_handle(s,input),*count=original_handle(s,counter);
    word(original_handle(s,code)->gem.vaddr,0,0x30500073u);
    /* Match the hardware operations with an original, unmodified RX view. */
    const u32 fs[]={0x010072d7,0x5e003157,0x5e01b1d7,0x5e023257,0x3e41052b,
        0x04800193,0x5e01c2d7,0x6225002b,0x665115ab,0x4a01862b,0x30500073};
    for(unsigned i=0;i<sizeof(fs)/4;i++)word(original_handle(s,code)->gem.vaddr,64+4*i,fs[i]);
    word(write->gem.vaddr,3844,0x1234);
    word(read->gem.vaddr,0,0x5678);
    word(count->gem.vaddr,4092,99);
    struct native_test_record r;
    test_record_init(s,&r,code,defaults);
    r.plan.fragment_program=(struct drm_opengpu_native_program_view){.handle=code,.offset=64,.bytes=sizeof(fs)};
    struct drm_opengpu_native_fragment_buffers b={
        .readable=9,.writable=1,
        .storage={[0]={.handle=data,.offset=3840,.bytes=512},[3]={.handle=input,.bytes=4}},
        .counter={.handle=counter,.offset=4080,.bytes=16}};
    assert(native_kernel_submit(s,&r.submit,NULL,NULL)==-EINVAL);
    r.submit.version=5;
    assert(native_kernel_submit(s,&r.submit,NULL,NULL)==-EINVAL);
    r.submit.reserved[1]=(uintptr_t)&b;
    s->gpu.hw.native_sources.fragment_buffers=false;
    assert(native_kernel_submit(s,&r.submit,NULL,NULL)==-EOPNOTSUPP);
    s->gpu.hw.native_sources.fragment_buffers=true;
    r.submit.flags=OPENGPU_GRAPHICS_TEXEL_FETCH_BOUNDS;
    assert(native_kernel_submit(s,&r.submit,NULL,NULL)==-EOPNOTSUPP);
    r.submit.flags=1u<<31;assert(native_kernel_submit(s,&r.submit,NULL,NULL)==-EINVAL);
    r.submit.flags=4;assert(native_kernel_submit(s,&r.submit,NULL,NULL)==-EOPNOTSUPP);
    r.submit.flags=2;
    b.storage[0].bytes=8192;assert(native_kernel_submit(s,&r.submit,NULL,NULL)==-ERANGE);
    b.storage[0].bytes=512;b.storage[3].handle=0xffff;
    assert(native_kernel_submit(s,&r.submit,NULL,NULL)==-ENOENT);
    b.storage[3].handle=input;
    b.counter.handle=data;b.counter.offset=4080;
    assert(native_kernel_submit(s,&r.submit,NULL,NULL)==-EINVAL);
    b.counter.handle=counter;
    /* Readers block the next writer. A read-only input still depends on
     * its prior writer but may share with other readers. */
    write->resv.read=calloc(1,sizeof(*write->resv.read));assert(write->resv.read);
    write->resv.read->refs=1;
    assert(native_kernel_submit(s,&r.submit,NULL,NULL)==-ETIMEDOUT);
    write->resv.read->signaled=true;
    read->resv.write=calloc(1,sizeof(*read->resv.write));assert(read->resv.write);
    read->resv.write->refs=1;
    assert(native_kernel_submit(s,&r.submit,NULL,NULL)==-ETIMEDOUT);
    assert(!s->count && r.submit.fence_seqno==0xfeed && !s->sync[r.submit.out_syncobj].fence);
    assert(read->refs==1 && write->refs==1 && count->refs==1);
    read->resv.write->signaled=true;
    assert(!native_kernel_submit(s,&r.submit,NULL,NULL));
    assert(s->count==1 && r.submit.fence_seqno!=0xfeed && s->sync[r.submit.out_syncobj].fence);
    assert(write->resv.write && count->resv.write && read->resv.read);
    memset(&b,0,sizeof(b));r.submit.flags=0;
    assert(!native_kernel_original_close(s,input) && !native_kernel_original_close(s,data) &&
           !native_kernel_original_close(s,counter));
    assert(write->refs==1 && read->refs==1 && count->refs==1);
    struct opengpu_sched_job *job=native_record(s,0);
    u32 va;
    assert(!opengpu_private_snapshot_native_job_address(job->native_owner,job->native_job_segment,&va));
    u32 frame=test_read_va(s,va+21*4),state=test_read_va(s,frame+292*4);
    u32 root=test_read_va(s,state+14*4),table=test_read_va(s,root+12*4),counters=test_read_va(s,root+14*4);
    assert(test_read_va(s,state+13*4)==2 && test_read_va(s,root)==0x47495202);
    assert(test_read_va(s,root+11*4)==2 && test_read_va(s,root+13*4)==2);
    assert(test_read_va(s,test_read_va(s,table+40)+4)==0x1234);
    assert(test_read_va(s,test_read_va(s,table+3*64+40))==0x5678);
    assert(test_read_va(s,test_read_va(s,counters+40)+12)==99);
    u32 pc=test_read_va(s,state+54*4);
    for(unsigned i=0;i<sizeof(fs)/4;i++)assert(test_read_va(s,pc+4*i)==fs[i]);
    assert(!native_kernel_run(s,0));
    assert(!native_kernel_retire(s,0,0));
    assert(!write->refs && !read->refs && !count->refs);
    assert(!native_kernel_session_destroy(s) && !live_allocations && !fixture_buffers);
    test_next_handle=0;
}

static void check_queued_uniform_policies(struct native_kernel_session *s,u32 active_mask,u32 first_vertex_bytes)
{
    assert(s && s->count==2);
    for(unsigned i=0;i<2;i++) {
        struct opengpu_sched_job *job=native_record(s,i);
        u32 va,flag=i?0:128;
        assert(!opengpu_private_snapshot_native_job_address(job->native_owner,job->native_job_segment,&va));
        u32 draw=test_read_va(s,va+16*4),frame=test_read_va(s,va+21*4),state=test_read_va(s,frame+292*4);
        assert(test_read_va(s,draw+327*4)==(2u|flag));
        if(!i)assert(test_read_va(s,draw+187*4)-test_read_va(s,draw+185*4)==first_vertex_bytes);
        u32 roots[]={test_read_va(s,draw+507*4),test_read_va(s,state+119*4)};
        for(unsigned stage=0;stage<2;stage++){
            u32 root=roots[stage];
            assert(test_read_va(s,root)==(0x47555201u|flag) && test_read_va(s,root+8)==(1u|flag));
            assert(test_read_va(s,root+24)==stage && test_read_va(s,root+28)==active_mask);
        }
    }
}

static void test_graphics_uniform_bounds(void)
{
    struct native_kernel_profile_word words[96],regs[5];
    native_test_profile_words(words,regs);
    for(unsigned i=0;i<96;i++){
        if(words[i].address==0x3ac)words[i].value=255;
        if(words[i].address==0x4f8)words[i].value=47;
    }
    struct native_kernel_profile *p=native_kernel_profile_create(words,96,regs,5);
    u64 value=0;
    assert(p && !native_kernel_profile_query(p,OPENGPU_PARAM_GRAPHICS_UNIFORM_BOUNDS,&value) && value==1);
    assert(!native_kernel_profile_query(p,OPENGPU_PARAM_VERTEX_ATTRIBUTE_BOUNDS,&value) && value==1);
    struct native_kernel_session *s=native_kernel_session_create_profile(7,p);
    native_kernel_profile_destroy(p);
    assert(s && s->gpu.hw.native_sources.uniform_bounds && s->gpu.hw.native_sources.vertex_bounds);
    test_next_handle=0;
    u32 code=test_gem(s,4096).handle,defaults=test_gem(s,4096).handle,ubo=test_gem(s,4096).handle;
    word(original_handle(s,code)->gem.vaddr,0,0x30500073u);
    struct native_test_record draws[2];
    for(unsigned i=0;i<2;i++) {
        struct native_test_record *r=&draws[i];
        test_record_init(s,r,code,defaults);
        r->plan.vertex_uniforms.active_mask=1;
        r->plan.vertex_uniforms.blocks[0]=(struct drm_opengpu_compute_uniform_view){.handle=ubo,.bytes=16};
        r->plan.fragment_uniforms=r->plan.vertex_uniforms;
        r->submit.flags=i?0:5;
        if(!i){
            s->gpu.hw.native_sources.vertex_bounds=false;
            assert(native_kernel_submit(s,&r->submit,NULL,NULL)==-EOPNOTSUPP);
            s->gpu.hw.native_sources.vertex_bounds=true;
            r->draw[327]=0x82;
            assert(native_kernel_submit(s,&r->submit,NULL,NULL)==-EINVAL);
            r->draw[327]=2;
            r->draw[35]=1;r->draw[37]=4;r->draw[42]=1;r->draw[189]=16;
            r->plan.bindings[0]=(struct drm_opengpu_compute_uniform_view){.handle=test_gem(s,4096).handle,.bytes=19};
            r->plan.vertex_scratch=(struct drm_opengpu_compute_uniform_view){.handle=test_gem(s,8192).handle,.bytes=8192};
            r->submit.flags=1;
            assert(native_kernel_submit(s,&r->submit,NULL,NULL)==-EINVAL);
            assert(!s->count);
            r->submit.flags=5;
        }
        assert(!native_kernel_submit(s,&r->submit,NULL,NULL) && r->draw[327]==2);
        r->submit.flags^=5;
    }
    check_queued_uniform_policies(s,1,19);
    for(unsigned i=0;i<2;i++){
        assert(!native_kernel_run(s,0));
        assert(!native_kernel_retire(s,0,0));
    }
    assert(!native_kernel_session_destroy(s) && !live_allocations && !fixture_buffers);
    test_next_handle=0;
}
int OPENGPU_NATIVE_SUBMIT_FIXTURE_MAIN(void)
{
    native_test_profile();
    test_graphics_uniform_bounds();
    test_native_fragment_submit();
    test_native_fragment_images();
    test_rejected_native_quarantine();
    test_reused_native_handle();
    struct native_kernel_session *s=native_kernel_session_create(7);assert(s);
#ifndef OPENGPU_NATIVE_MMIO
    test_geometry_async_dispatch(s);
#endif
    test_joint_geometry_submit();
    test_joint_geometry_texture_submit(false);
    test_joint_geometry_texture_submit(true);
    /* Traverse every driver-side admission allocation, including the raw
     * execution-chain node freed before drm_sched_job_arm on failure. */
    for(int gate=0;gate<4;gate++){
        struct opengpu_sched_job j={.gpu=&s->gpu};int baseline=live_allocations;
        private_alloc_fail_after=gate;int ret=opengpu_admission_job_prepare(&j);
        private_alloc_fail_after=-1;
        assert(ret==(gate<3?-ENOMEM:0));opengpu_admission_job_abort(&j);
        assert(live_allocations==baseline && !s->gpu.compute.admission_tail && !s->gpu.compute.execution_tail);
    }
    u32 code=test_gem(s,4096).handle,defaults=test_gem(s,4096).handle;
    word(original_handle(s,code)->gem.vaddr,0,0x30500073u);
    word(original_handle(s,defaults)->gem.vaddr,4,0x11223344u);
    struct native_test_record first,second;
    test_record_init(s,&first,code,defaults);test_record_init(s,&second,code,defaults);
    first.submit.flags=1;assert(native_kernel_submit(s,&first.submit,NULL,NULL)==-EOPNOTSUPP);
    first.submit.flags=2;assert(native_kernel_submit(s,&first.submit,NULL,NULL)==-EINVAL);
    assert(first.submit.fence_seqno==0xfeed && !s->head && s->context.references==1);first.submit.flags=0;
    s->copy_error=1;assert(native_kernel_submit(s,&first.submit,NULL,NULL)==-EFAULT);s->copy_error=0;
    assert(native_kernel_original_refcount(s,code)==1 && !s->head);
    /* A previously queued ordinary job has not run yet. No native GPU lease
     * may appear until it retires; completion must progress without submit_lock. */
    struct opengpu_render_context other={.gpu=&s->gpu,.references=1,.id=8};
    test_ordinary_queue(s,&other);
    assert(s->gpu.compute.ordinary_pending==1 && other.references==2);
    assert(native_kernel_submit(s,&first.submit,NULL,NULL)==-ETIMEDOUT);
    assert(first.submit.fence_seqno==0xfeed && !s->gpu.mmu.snapshot_leases && s->count==1);
    s->gpu.hw.wedged=true;
    assert(native_kernel_submit(s,&first.submit,NULL,NULL)==-EIO);
    assert(!s->gpu.mmu.snapshot_leases && s->count==1);s->gpu.hw.wedged=false;
    s->progress=test_retire_prior_ordinary;
    assert(!native_kernel_submit(s,&first.submit,test_observe,&test_observations));
    assert(test_ordinary_retire_progress==1 && !s->gpu.compute.ordinary_pending && other.references==1);
    assert(test_observations==4 && first.submit.fence_seqno!=0xfeed && s->context.references==3);
    assert(test_default_word(s,0)==0x11223344u && native_kernel_original_refcount(s,defaults)==2);
    word(original_handle(s,defaults)->gem.vaddr,4,0x55667788u);
    assert(!native_kernel_submit(s,&second.submit,test_observe,&test_observations));
    assert(test_observations==8 && s->context.references==5);
    assert(test_default_word(s,0)==0x11223344u && test_default_word(s,1)==0x55667788u);
    assert(native_kernel_original_refcount(s,defaults)==3 && native_kernel_session_destroy(s)==-EBUSY);
    /* Cancel a later entity job before either native predecessor has run.
     * Its self retirement is signaled, but the chain must retain both older
     * native owners. A still later ordinary entity cannot steal the credit. */
    struct opengpu_sched_job *cancelled=test_ordinary_queue(s,&other);
    struct dma_fence *cancelled_chain=dma_fence_get(cancelled->admission_chain);
    assert(!native_kernel_retire(s,2,-ECANCELED));
    assert(!dma_fence_is_signaled(cancelled_chain) && other.references==1);
    struct opengpu_sched_job *later=test_ordinary_queue(s,&other);
    assert(later->base.dependencies && later->base.dependencies->fence==cancelled_chain);
    assert(native_kernel_run(s,2)==-EBUSY && s->gpu.compute.ordinary_pending==1);
    assert(!native_kernel_original_close(s,defaults) && native_kernel_original_refcount(s,defaults)==2);
    assert(!native_kernel_original_close(s,code) && native_kernel_original_refcount(s,code)==2);
    assert(!native_kernel_run(s,0));
    assert(native_kernel_run(s,1)==-EBUSY);
    native_cpu_complete(s,&native_record(s,0)->base,0);
    /* Execution completion permits native2 while both owners, page tables,
     * private old/new data and original refs remain retained. Ordinary still
     * waits on retirement even after both execution fences are complete. */
    assert(!native_kernel_run(s,1));
    assert(native_kernel_original_refcount(s,defaults)==2 && s->context.references==5);
    assert(test_default_word(s,0)==0x11223344u && test_default_word(s,1)==0x55667788u);
    native_cpu_complete(s,&native_record(s,1)->base,-EIO);
    assert(native_kernel_run(s,2)==-EBUSY && !dma_fence_is_signaled(cancelled_chain));
    assert(!native_kernel_retire(s,0,0));
    assert(!dma_fence_is_signaled(cancelled_chain) && native_kernel_run(s,1)==-EBUSY);
    assert(native_kernel_original_refcount(s,defaults)==1 && s->context.references==3 && test_default_word(s,0)==0x55667788u);
    assert(!native_kernel_retire(s,0,-EIO));
    assert(!native_kernel_original_refcount(s,defaults) && !native_kernel_original_refcount(s,code));
    assert(dma_fence_is_signaled(cancelled_chain));dma_fence_put(cancelled_chain);
    assert(!native_kernel_run(s,0) && !native_kernel_retire(s,0,0));
    assert(!s->gpu.compute.ordinary_pending && other.references==1);
    dma_fence_put(other.last_fence);
    assert(!native_kernel_session_destroy(s));assert(!live_allocations && !fixture_buffers);
    puts("native submit: actual ioctl/scheduler/owner/MMU, two prepared snapshots, post-producer observer, real file-close/job refs and independent retirement, prior-ordinary timeout/fault/progress and cross-entity cancelled-predecessor chain PASS (CPU only; modeled hardware kick)");return 0;
}
