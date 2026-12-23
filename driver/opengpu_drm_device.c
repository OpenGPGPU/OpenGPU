// SPDX-License-Identifier: GPL-2.0
/* Platform-owned DRM node, GEM objects, dma-buf synchronization and UAPI. */
#include <linux/module.h>
#include <linux/dma-buf.h>
#include <drm/drm_drv.h>
#include <drm/clients/drm_client_setup.h>
#include <drm/drm_fourcc.h>
#include <drm/drm_fbdev_dma.h>
#include <drm/drm_gem_dma_helper.h>
#include <drm/drm_ioctl.h>
#include <drm/drm_gem_dma_helper.h>
#include <drm/drm_managed.h>
#include <drm/drm_prime.h>
#include "opengpu_drm_device.h"
#include "opengpu_drm.h"
#include "opengpu_cache_range.h"
#include "opengpu_backing_identity.h"

MODULE_IMPORT_NS("DMA_BUF");

DEFINE_DRM_GEM_DMA_FOPS(opengpu_drm_fops);

static const struct drm_ioctl_desc opengpu_drm_ioctls[] = {
    DRM_IOCTL_DEF_DRV(OPENGPU_CREATE_BUFFER,
                      opengpu_drm_create_buffer_ioctl,
                      DRM_RENDER_ALLOW),
    DRM_IOCTL_DEF_DRV(OPENGPU_SUBMIT, opengpu_compute_drm_ioctl,
                      DRM_RENDER_ALLOW),
    DRM_IOCTL_DEF_DRV(OPENGPU_CONTEXT_CREATE,
                      opengpu_compute_context_create_ioctl,
                      DRM_RENDER_ALLOW),
    DRM_IOCTL_DEF_DRV(OPENGPU_CONTEXT_DESTROY,
                      opengpu_compute_context_destroy_ioctl,
                      DRM_RENDER_ALLOW),
    DRM_IOCTL_DEF_DRV(OPENGPU_COMPUTE_FAULT,
                      opengpu_compute_fault_ioctl,
                      DRM_RENDER_ALLOW),
    DRM_IOCTL_DEF_DRV(OPENGPU_CONTEXT_RESET,
                      opengpu_compute_context_reset_ioctl,
                      DRM_RENDER_ALLOW),
    DRM_IOCTL_DEF_DRV(OPENGPU_RESOURCE_BIND,
                      opengpu_compute_resource_bind_ioctl,
                      DRM_RENDER_ALLOW),
    DRM_IOCTL_DEF_DRV(OPENGPU_RESOURCE_UNBIND,
                      opengpu_compute_resource_unbind_ioctl,
                      DRM_RENDER_ALLOW),
    DRM_IOCTL_DEF_DRV(OPENGPU_GET_PARAM, opengpu_compute_get_param_ioctl,
                      DRM_RENDER_ALLOW),
    DRM_IOCTL_DEF_DRV(OPENGPU_BLIT, opengpu_compute_blit_ioctl,
                      DRM_RENDER_ALLOW),
    DRM_IOCTL_DEF_DRV(OPENGPU_FILL, opengpu_compute_fill_ioctl,
                      DRM_RENDER_ALLOW),
    DRM_IOCTL_DEF_DRV(OPENGPU_STRIDED_BLIT,
                      opengpu_compute_strided_blit_ioctl,
                      DRM_RENDER_ALLOW),
    DRM_IOCTL_DEF_DRV(OPENGPU_RESOLVE, opengpu_compute_resolve_ioctl,
                      DRM_RENDER_ALLOW),
    DRM_IOCTL_DEF_DRV(OPENGPU_INVALIDATE,
                      opengpu_compute_invalidate_ioctl,
                      DRM_RENDER_ALLOW),
    DRM_IOCTL_DEF_DRV(OPENGPU_COMPUTE, opengpu_compute_launch_ioctl,
                      DRM_RENDER_ALLOW),
    DRM_IOCTL_DEF_DRV(OPENGPU_COMPUTE_TEXTURES, opengpu_compute_textures_ioctl,
                      DRM_RENDER_ALLOW),
    DRM_IOCTL_DEF_DRV(OPENGPU_COMPUTE_STORAGE, opengpu_compute_storage_ioctl,
                      DRM_RENDER_ALLOW),
    DRM_IOCTL_DEF_DRV(OPENGPU_COMPUTE_RESOURCES, opengpu_compute_resources_ioctl,
                      DRM_RENDER_ALLOW),
    DRM_IOCTL_DEF_DRV(OPENGPU_COMPUTE_IMAGES, opengpu_compute_images_ioctl,
                      DRM_RENDER_ALLOW),
    DRM_IOCTL_DEF_DRV(OPENGPU_COMPUTE_TEXTURED_IMAGES, opengpu_compute_textured_images_ioctl,
                      DRM_RENDER_ALLOW),
    DRM_IOCTL_DEF_DRV(OPENGPU_COMPUTE_IMAGE_RESOURCES, opengpu_compute_image_resources_ioctl,
                      DRM_RENDER_ALLOW),
    DRM_IOCTL_DEF_DRV(OPENGPU_COMPUTE_COUNTER_RESOURCES, opengpu_compute_counter_resources_ioctl,
                      DRM_RENDER_ALLOW),
    DRM_IOCTL_DEF_DRV(OPENGPU_COMPUTE_UNIFORM_RESOURCES, opengpu_compute_uniform_resources_ioctl,
                      DRM_RENDER_ALLOW),
    DRM_IOCTL_DEF_DRV(OPENGPU_COMPUTE_COUNTER_SOURCE_RESOURCES, opengpu_compute_counter_source_resources_ioctl,
                      DRM_RENDER_ALLOW),
    DRM_IOCTL_DEF_DRV(OPENGPU_COMPUTE_INDIRECT_RESOURCES, opengpu_compute_indirect_resources_ioctl,
                      DRM_RENDER_ALLOW),
    DRM_IOCTL_DEF_DRV(OPENGPU_SUBMIT_NATIVE_BINNED, opengpu_native_binned_ioctl,
                      DRM_RENDER_ALLOW),
    DRM_IOCTL_DEF_DRV(OPENGPU_SUBMIT_TESSELLATION_JOINT, opengpu_protected_tessellation_joint_ioctl,
                      DRM_RENDER_ALLOW),
    DRM_IOCTL_DEF_DRV(OPENGPU_SUBMIT_TESSELLATION_JOINT_GEOMETRY,
                      opengpu_protected_tessellation_joint_geometry_ioctl, DRM_RENDER_ALLOW),
    DRM_IOCTL_DEF_DRV(OPENGPU_JOINT_FEEDBACK, opengpu_joint_feedback_ioctl, DRM_RENDER_ALLOW),
    DRM_IOCTL_DEF_DRV(OPENGPU_VISIBILITY_QUERY, opengpu_visibility_query_ioctl, DRM_RENDER_ALLOW),
    DRM_IOCTL_DEF_DRV(OPENGPU_GET_FAULT, opengpu_compute_get_fault_ioctl,
                      DRM_RENDER_ALLOW),
    DRM_IOCTL_DEF_DRV(OPENGPU_QUERY, opengpu_compute_query_ioctl,
                      DRM_RENDER_ALLOW),
};

int opengpu_drm_create_buffer_ioctl(struct drm_device *drm, void *data,
                                    struct drm_file *file_priv)
{
    struct drm_opengpu_create_buffer *args = data;
    struct drm_mode_create_dumb dumb = {
        .width = args->width,
        .height = args->height,
        .bpp = args->bpp,
    };
    int ret;

    if (!args->width || !args->height || args->bpp != 32)
        return -EINVAL;
    ret = drm_gem_dma_dumb_create_internal(file_priv, drm, &dumb);
    if (ret)
        return ret;
    args->handle = dumb.handle;
    args->pitch = dumb.pitch;
    args->size = dumb.size;
    ret = drm_gem_dumb_map_offset(file_priv, drm, dumb.handle,
                                  &args->offset);
    if (ret) {
        struct drm_gem_close close = { .handle = dumb.handle };
        drm_gem_handle_delete(file_priv, close.handle);
        return ret;
    }
    return 0;
}

/* Drop the shared-L2 lines covering a GEM object.  Called from the dma-buf
 * end_cpu_access hook after the caller wrote to a CPU mapping: the CPU does
 * not write the GPU L2, so a page it cached earlier could otherwise shadow
 * the new contents. */
static int opengpu_gem_invalidate(struct drm_gem_object *obj)
{
    struct opengpu_device *gpu = dev_get_drvdata(obj->dev->dev);
    struct drm_gem_dma_object *dma_obj = to_drm_gem_dma_obj(obj);
    struct opengpu_cache_range range;
    int ret;

    if (!(gpu->hw.capabilities & GPU_CAP_UNIFIED_COMMANDS))
        return 0;
    ret = opengpu_cache_invalidate_range((u64)dma_obj->dma_addr,
                                          (u64)obj->size, &range);
    if (ret <= 0)
        return ret < 0 ? -ERANGE : 0;
    return opengpu_hw_invalidate_sync(gpu, range.address, range.bytes,
                                      false);
}

static int opengpu_dma_buf_begin_cpu_access(struct dma_buf *dmabuf,
                                            enum dma_data_direction direction)
{
    (void)dmabuf;
    (void)direction;
    return 0;
}

static int opengpu_dma_buf_end_cpu_access(struct dma_buf *dmabuf,
                                          enum dma_data_direction direction)
{
    /* A pure CPU read does not invalidate the GPU's copy. */
    if (direction == DMA_FROM_DEVICE)
        return 0;
    return opengpu_gem_invalidate(dmabuf->priv);
}

static const struct dma_buf_ops opengpu_dmabuf_ops = {
    .attach = drm_gem_map_attach,
    .detach = drm_gem_map_detach,
    .map_dma_buf = drm_gem_map_dma_buf,
    .unmap_dma_buf = drm_gem_unmap_dma_buf,
    .release = drm_gem_dmabuf_release,
    .mmap = drm_gem_dmabuf_mmap,
    .vmap = drm_gem_dmabuf_vmap,
    .vunmap = drm_gem_dmabuf_vunmap,
    .begin_cpu_access = opengpu_dma_buf_begin_cpu_access,
    .end_cpu_access = opengpu_dma_buf_end_cpu_access,
};

/* A GEM holds its import attachment and each OpenGPU dma-buf owns a GEM
 * reference, so the chain remains alive while the submitted objects are held.
 * Mapped scatterlists cannot in general establish foreign physical identity. */
static enum opengpu_backing_kind opengpu_gem_backing_step(
    const void *object, const void **next)
{
    const struct drm_gem_object *gem = object;
    const struct dma_buf *buf;

    if (!gem->import_attach)
        return OPENGPU_BACKING_LOCAL;
    buf = gem->import_attach->dmabuf;
    if (!buf)
        return OPENGPU_BACKING_INVALID;
    if (buf->ops != &opengpu_dmabuf_ops) {
        *next = buf;
        return OPENGPU_BACKING_FOREIGN;
    }
    *next = buf->priv;
    return OPENGPU_BACKING_WRAPPER;
}

/* Foreign dma-buf identities do not prove that distinct buffers have disjoint
 * pages. Reject uncertainty when a texture may alias a writable kernarg. */
int opengpu_gem_backings_proven_disjoint(struct drm_gem_object *a,
                                         struct drm_gem_object *b)
{
    struct opengpu_backing_identity left, right;

    if (!opengpu_backing_identity_resolve(a, opengpu_gem_backing_step, &left) ||
        !opengpu_backing_identity_resolve(b, opengpu_gem_backing_step, &right))
        return -EINVAL;
    if (left.kind != OPENGPU_BACKING_LOCAL || right.kind != OPENGPU_BACKING_LOCAL)
        return -EOPNOTSUPP;
    return opengpu_backing_identity_equal(&left, &right) ? -EINVAL : 0;
}

int opengpu_gem_backings_same(struct drm_gem_object *a,
                              struct drm_gem_object *b, bool *same)
{
    struct opengpu_backing_identity left, right;

    if (!same ||
        !opengpu_backing_identity_resolve(a, opengpu_gem_backing_step, &left) ||
        !opengpu_backing_identity_resolve(b, opengpu_gem_backing_step, &right))
        return -EINVAL;
    *same = opengpu_backing_identity_equal(&left, &right);
    return 0;
}

int opengpu_gem_backings_disjoint(struct drm_gem_object *const *objects,
                                  unsigned int count)
{
    struct opengpu_backing_identity identities[9];
    unsigned int i, n = 0, j;

    if (count > ARRAY_SIZE(identities) || (count && !objects))
        return -EINVAL;
    for (i = 0; i < count; i++) {
        if (!objects[i])
            continue;
        if (!opengpu_backing_identity_resolve(objects[i],
                opengpu_gem_backing_step, &identities[n]))
            return -EINVAL;
        for (j = 0; j < n; j++) {
            if (opengpu_backing_identity_equal(&identities[j], &identities[n]))
                return -EINVAL;
        }
        n++;
    }
    return 0;
}

static struct dma_buf *opengpu_gem_prime_export(struct drm_gem_object *obj,
                                                int flags)
{
    DEFINE_DMA_BUF_EXPORT_INFO(exp_info);

    exp_info.ops = &opengpu_dmabuf_ops;
    exp_info.size = obj->size;
    exp_info.flags = flags;
    exp_info.priv = obj;
    exp_info.resv = obj->resv;
    /* Take the device and GEM references that drm_gem_dmabuf_release drops,
     * and share the object's reservation; a bare dma_buf_export underflows
     * both refcounts when the export fd is closed. */
    return drm_gem_dmabuf_export(obj->dev, &exp_info);
}

/* The GEM DMA helpers keep their object-function wrappers private, so mirror
 * them here and add the dma-buf export that carries the CPU-access hooks. */
static void opengpu_gem_free(struct drm_gem_object *obj)
{
    drm_gem_dma_free(to_drm_gem_dma_obj(obj));
}

static void opengpu_gem_print_info(struct drm_printer *p, unsigned int indent,
                                   const struct drm_gem_object *obj)
{
    drm_gem_dma_print_info(to_drm_gem_dma_obj(
        (struct drm_gem_object *)obj), p, indent);
}

static struct sg_table *opengpu_gem_get_sg_table(struct drm_gem_object *obj)
{
    return drm_gem_dma_get_sg_table(to_drm_gem_dma_obj(obj));
}

static int opengpu_gem_vmap(struct drm_gem_object *obj, struct iosys_map *map)
{
    return drm_gem_dma_vmap(to_drm_gem_dma_obj(obj), map);
}

static int opengpu_gem_mmap(struct drm_gem_object *obj,
                            struct vm_area_struct *vma)
{
    return drm_gem_dma_mmap(to_drm_gem_dma_obj(obj), vma);
}

static const struct drm_gem_object_funcs opengpu_gem_funcs = {
    .free = opengpu_gem_free,
    .print_info = opengpu_gem_print_info,
    .get_sg_table = opengpu_gem_get_sg_table,
    .vmap = opengpu_gem_vmap,
    .mmap = opengpu_gem_mmap,
    .vm_ops = &drm_gem_dma_vm_ops,
    .export = opengpu_gem_prime_export,
};

static struct drm_gem_object *opengpu_gem_create_object(struct drm_device *drm,
                                                        size_t size)
{
    struct drm_gem_dma_object *dma_obj;

    (void)drm;
    (void)size;
    dma_obj = kzalloc(sizeof(*dma_obj), GFP_KERNEL);
    if (!dma_obj)
        return ERR_PTR(-ENOMEM);
    dma_obj->base.funcs = &opengpu_gem_funcs;
    return &dma_obj->base;
}

static const struct drm_driver opengpu_drm_driver = {
    .driver_features = DRIVER_MODESET | DRIVER_GEM | DRIVER_ATOMIC |
                       DRIVER_RENDER | DRIVER_SYNCOBJ,
    .name = "opengpu",
    .desc = "RISC-V SIMT OpenGPU",
    .major = 1,
    .minor = 9,
    .fops = &opengpu_drm_fops,
    .open = opengpu_compute_drm_open,
    .postclose = opengpu_compute_drm_postclose,
    .ioctls = opengpu_drm_ioctls,
    .num_ioctls = ARRAY_SIZE(opengpu_drm_ioctls),
    .gem_create_object = opengpu_gem_create_object,
    .fbdev_probe = drm_fbdev_dma_driver_fbdev_probe,
    DRM_GEM_DMA_DRIVER_OPS,
};

int opengpu_drm_init(struct opengpu_device *gpu, bool render_only)
{
    struct opengpu_drm *drm;

    drm = devm_drm_dev_alloc(gpu->dev, &opengpu_drm_driver,
                              struct opengpu_drm, drm);
    if (IS_ERR(drm))
        return PTR_ERR(drm);
    drm->gpu = gpu;
    if (render_only)
        drm->drm.driver_features &= ~(DRIVER_MODESET | DRIVER_ATOMIC);
    gpu->drm = drm;
    return 0;
}

int opengpu_drm_register(struct opengpu_device *gpu)
{
    int ret = drm_dev_register(&gpu->drm->drm, 0);

    if (!ret) {
        dev_info(gpu->dev, "OPENGPU DRM PASS: card registered, formats=RGBA8888,XRGB8888\n");
        if (gpu->drm->drm.driver_features & DRIVER_MODESET)
            drm_client_setup(&gpu->drm->drm,
                             drm_format_info(DRM_FORMAT_XRGB8888));
    }
    return ret;
}

void opengpu_drm_unregister(struct opengpu_device *gpu)
{
    drm_dev_unregister(&gpu->drm->drm);
}
