/* SPDX-License-Identifier: MIT */
/* Four independent GL image bindings. The TGSI unit order is private to Mesa. */
static struct drm_opengpu_compute_uniform_view public_image_views[4];
static bool robust_fragment_images, combined_outputs, combined_stores;
static GLenum fragment_image_atomics;
static GLenum fragment_image_target;

static unsigned combined_block_bytes(unsigned slot)
{
    /* The atomic word fits in every view. Only the first slot words of
     * saved[] fit in the robust case, despite identical backing sizes. */
    if (robust_fragment_images) return 4 * (1 + slot);
    return combined_stores ? 32 : 16;
}

static int submit_public_fragment_images(unsigned long request, void *argument)
{
    assert(request == DRM_IOCTL_OPENGPU_SUBMIT_NATIVE_BINNED && !sample_expected.submits);
    const struct drm_opengpu_submit_native_binned *draw = argument;
    const unsigned flags = robust_fragment_images ? OPENGPU_GRAPHICS_UNIFORM_BOUNDS |
        OPENGPU_VERTEX_ATTRIBUTE_BOUNDS | OPENGPU_GRAPHICS_TEXEL_FETCH_BOUNDS | OPENGPU_FRAGMENT_BUFFER_BOUNDS : 0;
    assert(draw->version == OPENGPU_NATIVE_LAYERED_IMAGE_SUBMIT_VERSION && draw->flags == flags &&
           draw->plan_count == 1 && draw->reserved[1]);
    const struct drm_opengpu_native_fragment_resources *res = (const void *)(uintptr_t)draw->reserved[1];
    if (combined_outputs) {
        public_fragment_views = res->buffers;
        assert(res->buffers.readable == 15 && res->buffers.writable == (combined_stores ? 15 : 0) && !res->buffers.counter.handle);
        for (unsigned i = 0; i < 4; ++i) {
            const struct drm_opengpu_compute_uniform_view *v = &res->buffers.storage[i];
            assert(v->handle && v->offset == 256 && v->bytes == combined_block_bytes(i));
        }
    } else {
        assert(!memcmp(&res->buffers, &(struct drm_opengpu_native_fragment_buffers){0}, sizeof(res->buffers)));
    }
    const bool volume = fragment_image_target == GL_TEXTURE_3D;
    const bool cube = fragment_image_target == GL_TEXTURE_CUBE_MAP;
    const bool array = fragment_image_target == GL_TEXTURE_2D_ARRAY;
    const unsigned layers = array ? 2 : 1;
    const unsigned depth = volume ? 2 : 1;
    const unsigned planes = cube ? 6 : layers * depth;
    unsigned writes = 0;
    for (unsigned i = 0; i < 4; ++i) {
        const struct drm_opengpu_compute_image_view *v = &res->images[i];
        const bool write = !!(v->flags & OPENGPU_COMPUTE_IMAGE_WRITE);
        const bool rw = write && fragment_image_atomics;
        const unsigned format = rw ? (fragment_image_atomics == GL_R32F ? 29 : fragment_image_atomics == GL_R32I ? 13 : 14) : 26;
        assert(v->slot && v->flags == (OPENGPU_COMPUTE_IMAGE_BY_SIZE |
               ((cube || array || volume) ? OPENGPU_COMPUTE_IMAGE_LAYERED : 0) |
               (rw ? OPENGPU_COMPUTE_IMAGE_READ : 0) |
               (write ? OPENGPU_COMPUTE_IMAGE_WRITE : OPENGPU_COMPUTE_IMAGE_READ)));
        assert(v->target == (volume ? 3u : cube ? 2u : array ? 1u : 0u) && v->level == 1 &&
               v->offset == (rw ? 512 : volume ? 4096 : 1024 * planes) && v->row_pitch == 64 &&
               v->storage_format == format && v->image_format == format && v->width == 4 && v->height == 4 &&
               v->depth == depth && v->layers == layers && v->slice_pitch == (volume ? 256 : 0) &&
               v->layer_pitch == ((cube || array) ? 256 : 0) && !v->layer);
        writes += write;
        public_image_views[i] = (struct drm_opengpu_compute_uniform_view){
            .handle = v->slot, .offset = v->offset, .bytes = 256 * planes,
        };
        for (unsigned j = 0; j < i; ++j) assert(v->slot != res->images[j].slot);
    }
    assert(writes == 1);
    return combined_outputs ? submit_public_color_draw(argument, public_mrt_colors, 4) :
                              submit_public_textured_draw(argument);
}

static int wait_public_fragment_images(unsigned handle, int *status)
{
    if (!sample_live_directory)
        return sample_fixture_wait(handle, status);
    assert(handle == sample_expected.syncobj && !native_kernel_syncobj_status(session, handle));
    native_sample_gl_images_live(session, sample_live_directory, &sample_live_plan,
                                 combined_outputs ? public_mrt_colors : &public_texture_color,
                                 public_image_views, combined_outputs ? public_fragment_views.storage : NULL);
    *status = native_kernel_syncobj_status(session, handle);
    assert(*status == 1);
    ++sample_expected.waits;
    return 0;
}

static int public_fragment_images(const char *graphics_profile, const char *compute_profile,
                                  const char *directory, bool robust, GLenum target)
{
    const bool float_exchange = fragment_image_atomics == GL_R32F;
    const bool signed_image_atomics = fragment_image_atomics == GL_R32I;
    robust_fragment_images = robust;
    fragment_image_target = target;
    const bool layered = target != GL_TEXTURE_2D;
    const bool volume = target == GL_TEXTURE_3D;
    const bool cube = target == GL_TEXTURE_CUBE_MAP;
    const unsigned layers = cube ? 6 : layered ? 2 : 1;
    const unsigned planes[] = {volume ? 4 : layers, layers, volume ? 1 : layers};
    const unsigned first_level = robust ? 0 : 1, end_level = robust ? 3 : 2;
    rendered_compute.host = native_rendered_compute_open(compute_profile);
    native_compute_ioctl = rendered_compute_request;
    struct st_manager manager;
    struct st_context_iface *context = public_texture_context_ex(&manager, graphics_profile, directory,
        submit_public_fragment_images, false, robust, false, robust);
    native_sync_wait = wait_public_fragment_images;
    if (robust) {
        gl_require_integer(GL_MAJOR_VERSION, 3);
        gl_require_integer(GL_MINOR_VERSION, 2);
        GLboolean enabled = GL_FALSE;
        glGetBooleanv(GL_CONTEXT_ROBUST_ACCESS_KHR, &enabled);
        assert(glGetError() == GL_NO_ERROR && enabled);
    } else {
        check_default_es31_version(&manager);
    }
    check_graphics_storage_limits(&manager, true);
    /* Mesa counts the four compute and four fragment image uniforms. */
    gl_require_integer(GL_MAX_COMBINED_IMAGE_UNIFORMS, 8);
    gl_require_integer(GL_MAX_COMBINED_SHADER_OUTPUT_RESOURCES, 12);
    const PFNGLBINDIMAGETEXTUREPROC bind_image =
        (PFNGLBINDIMAGETEXTUREPROC)_glapi_get_proc_address("glBindImageTexture");
    const PFNGLTEXSTORAGE2DPROC storage =
        (PFNGLTEXSTORAGE2DPROC)_glapi_get_proc_address("glTexStorage2D");
    const PFNGLMEMORYBARRIERPROC barrier =
        (PFNGLMEMORYBARRIERPROC)_glapi_get_proc_address("glMemoryBarrier");
    const PFNGLTEXSTORAGE3DPROC storage3d =
        (PFNGLTEXSTORAGE3DPROC)_glapi_get_proc_address("glTexStorage3D");
    assert(bind_image && storage && barrier && (!layered || storage3d));

    GLuint framebuffer, textures[4], texels[4][6][16][4];
    GLuint lower[4][6][64][4], upper[4][6][4][4];
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    const unsigned count = combined_outputs ? 4 : 1;
    GLuint colors[4], buffers[4];
    GLenum targets[4];
    GLuint guards[3][64][4];
    if (volume) {
        glGenTextures(1, colors);
        glBindTexture(GL_TEXTURE_3D, colors[0]);
        storage3d(GL_TEXTURE_3D, 3, GL_RGBA32UI, 4, 4, 4);
        for (unsigned level = 0; level < 3; ++level) {
            const unsigned side = 4u >> level;
            for (unsigned i = 0; i < side * side * side; ++i)
                for (unsigned c = 0; c < 4; ++c)
                    guards[level][i][c] = 0x75000000u + (level << 16) + 4 * i + c;
            glTexSubImage3D(GL_TEXTURE_3D, level, 0, 0, 0, side, side, side,
                            GL_RGBA_INTEGER, GL_UNSIGNED_INT, guards[level]);
        }
    }
    for (unsigned i = 0; i < count; ++i) {
        targets[i] = GL_COLOR_ATTACHMENT0 + i;
        if (volume) {
            glFramebufferTextureLayer(GL_FRAMEBUFFER, targets[i], colors[i], 1, 1);
            continue;
        }
        colors[i] = new_sample_renderbuffer(NULL, GL_RGBA32UI, 1, 2, 2);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, targets[i], GL_RENDERBUFFER, colors[i]);
    }
    glDrawBuffers(count, targets);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    for (unsigned i = 0; i < count; ++i)
        glClearBufferuiv(GL_COLOR, i, (GLuint[4]){0});
    const GLuint seeds[] = {7, 19, 43, 101};
    if (combined_outputs) {
        glGenBuffers(4, buffers);
        for (unsigned i = 0; i < 4; ++i) {
            GLuint words[80];
            memset(words, 0xa5, sizeof(words));
            words[64] = seeds[i];
            glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffers[i]);
            glBufferData(GL_SHADER_STORAGE_BUFFER, sizeof(words), words, GL_STATIC_DRAW);
            glBindBufferRange(GL_SHADER_STORAGE_BUFFER, i, buffers[i], 256, combined_block_bytes(i));
        }
    }
    const GLuint vertex = bind_gl_triangle();
    glViewport(0, 0, 2, 2);
    /* Exercise the full public namespace with four active shader images.
     * The read units share their low six bits to expose truncated indices. */
    const bool sparse = robust && !combined_outputs && !layered && !fragment_image_atomics;
    const GLuint units[] = {0, sparse ? 191 : 1, sparse ? 64 : 2, sparse ? 128 : 3};
    gl_require_integer(GL_MAX_IMAGE_UNITS, 192);
    glGenTextures(4, textures);
    for (unsigned i = 0; i < 4; ++i) {
        for (unsigned z = 0; z < planes[0]; ++z) {
            for (unsigned p = 0; p < 64; ++p)
                for (unsigned c = 0; c < 4; ++c) {
                    const unsigned tag = (z << 20) + (i << 16) + (p << 8) + c;
                    lower[i][z][p][c] = 0x42000000u + tag;
                    if (z < planes[1] && p < 16) texels[i][z][p][c] = 0x81000000u + tag;
                    if (z < planes[2] && p < 4) upper[i][z][p][c] = 0x63000000u + tag;
                }
        }
        glBindTexture(target, textures[i]);
        if (fragment_image_atomics && i == 1) {
            const GLenum format = fragment_image_atomics;
            storage(target, 3, format, 8, 8);
            for (unsigned level = 0; level < 3; ++level) {
                const unsigned side = 8 >> level;
                GLuint (*values)[4] = level == 0 ? lower[i][0] : level == 1 ? texels[i][0] : upper[i][0];
                GLuint red[64];
                for (unsigned p = 0; p < side * side; ++p) {
                    red[p] = values[p][0];
                    values[p][1] = values[p][2] = 0;
                    values[p][3] = float_exchange ? 0x3f800000u : 1;
                }
                glTexSubImage2D(target, level, 0, 0, side, side, float_exchange ? GL_RED : GL_RED_INTEGER,
                                float_exchange ? GL_FLOAT : signed_image_atomics ? GL_INT : GL_UNSIGNED_INT, red);
            }
            bind_image(units[i], textures[i], 1, GL_FALSE, 0, GL_READ_WRITE, format);
            assert(glGetError() == GL_NO_ERROR);
            continue;
        }
        if (layered && !cube) storage3d(target, 3, GL_RGBA32UI, 8, 8, planes[0]);
        else storage(target, robust ? 3 : 2, GL_RGBA32UI, 8, 8);
        const void *levels[] = {lower[i], texels[i], upper[i]};
        for (unsigned level = first_level; level < end_level; ++level) {
            const unsigned side = 8 >> level;
            if (cube) {
                for (unsigned face = 0; face < 6; ++face)
                    glTexSubImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X + face, level, 0, 0, side, side,
                                    GL_RGBA_INTEGER, GL_UNSIGNED_INT,
                                    (const GLuint *)levels[level] + face * side * side * 4);
            } else if (layered)
                glTexSubImage3D(target, level, 0, 0, 0, side, side, planes[level], GL_RGBA_INTEGER,
                                GL_UNSIGNED_INT, levels[level]);
            else
                glTexSubImage2D(target, level, 0, 0, side, side, GL_RGBA_INTEGER, GL_UNSIGNED_INT, levels[level]);
        }
        bind_image(units[i], textures[i], 1, layered, 0, i == 1 ? GL_WRITE_ONLY : GL_READ_ONLY, GL_RGBA32UI);
        assert(glGetError() == GL_NO_ERROR);
    }
    if (sparse) {
        const PFNGLGETINTEGERI_VPROC indexed =
            (PFNGLGETINTEGERI_VPROC)_glapi_get_proc_address("glGetIntegeri_v");
        assert(indexed);
        bind_image(192, textures[0], 1, GL_FALSE, 0, GL_READ_ONLY, GL_RGBA32UI);
        assert(glGetError() == GL_INVALID_VALUE);
        for (unsigned i = 0; i < 4; ++i) {
            GLint name = 0;
            indexed(GL_IMAGE_BINDING_NAME, units[i], &name);
            assert(glGetError() == GL_NO_ERROR && (GLuint)name == textures[i]);
        }
    }
    char fs[2048];
    const char *type = cube ? "uimageCube" : volume ? "uimage3D" : "uimage2DArray";
    const int length = combined_outputs ? snprintf(fs, sizeof(fs),
        "#version %u es\nprecision highp int;"
        "layout(rgba32ui,binding=3) readonly uniform highp uimage2D a;"
        "layout(rgba32ui,binding=1) writeonly uniform highp uimage2D dst;"
        "layout(rgba32ui,binding=0) readonly uniform highp uimage2D b;"
        "layout(rgba32ui,binding=2) readonly uniform highp uimage2D d;"
        "layout(std430,binding=0) %s buffer Data { uint value; %s } data[4];"
        "layout(location=0) out uvec4 colors[4];"
        "void main(){ivec2 p=ivec2(gl_FragCoord.xy)+ivec2(1);uvec4 first=imageLoad(a,p);"
        "uvec4 v=uvec4(first.r,imageLoad(b,p).g,imageLoad(d,p).b,first.a);imageStore(dst,p,v);"
        "%s}", robust ? 320u : 310u, combined_stores ? "" : "readonly", combined_stores ? "uint saved[4];" : "", combined_stores ?
        "uint t=atomicAdd(data[0].value,1u);data[0].saved[t&3u]=v.x;colors[0]=v+t;"
        "t=atomicAdd(data[1].value,1u);data[1].saved[t&3u]=v.y;colors[1]=v+t;"
        "t=atomicAdd(data[2].value,1u);data[2].saved[t&3u]=v.z;colors[2]=v+t;"
        "t=atomicAdd(data[3].value,1u);data[3].saved[t&3u]=v.w;colors[3]=v+t;" :
        "colors[0]=v+data[0].value;colors[1]=v+data[1].value;"
        "colors[2]=v+data[2].value;colors[3]=v+data[3].value;") :
        float_exchange ? snprintf(fs, sizeof(fs),
        "#version 320 es\nprecision highp int;precision highp float;"
        "layout(rgba32ui,binding=3) readonly uniform highp uimage2D a;"
        "layout(r32f,binding=1) uniform highp image2D dst;"
        "layout(rgba32ui,binding=0) readonly uniform highp uimage2D b;"
        "layout(rgba32ui,binding=2) readonly uniform highp uimage2D d;"
        "layout(location=0) out uvec4 color;"
        "void main(){ivec2 p=ivec2(gl_FragCoord.xy)+ivec2(1);"
        "uint miss=floatBitsToUint(imageAtomicExchange(dst,ivec2(-1,p.y),1.0));"
        "miss|=floatBitsToUint(imageAtomicExchange(dst,ivec2(p.x,4),2.0));"
        "miss|=floatBitsToUint(imageAtomicExchange(dst,ivec2(16,0),3.0));"
        "uint old=floatBitsToUint(imageAtomicExchange(dst,p,uintBitsToFloat(0x80000000u)));"
        "uint v=(imageLoad(b,p).r|imageLoad(d,p).r)^0xbe800000u;"
        "uint zero=floatBitsToUint(imageAtomicExchange(dst,p,uintBitsToFloat(v)));"
        "uint next=imageLoad(a,p).r^0xbe800000u;"
        "uint prior=floatBitsToUint(imageAtomicExchange(dst,ivec2(0),uintBitsToFloat(next)));"
        "color=uvec4(old,miss,prior,zero);}") :
        signed_image_atomics ? snprintf(fs, sizeof(fs),
        "#version 320 es\nprecision highp int;"
        "layout(rgba32ui,binding=3) readonly uniform highp uimage2D a;"
        "layout(r32i,binding=1) uniform highp iimage2D dst;"
        "layout(rgba32ui,binding=0) readonly uniform highp uimage2D b;"
        "layout(rgba32ui,binding=2) readonly uniform highp uimage2D d;"
        "layout(location=0) out uvec4 color;"
        "void main(){ivec2 p=ivec2(gl_FragCoord.xy)+ivec2(1);"
        "int x=imageAtomicAdd(dst,ivec2(-1,p.y),7);"
        "int y=imageAtomicAdd(dst,ivec2(p.x,4),9);"
        "int miss=imageAtomicCompSwap(dst,ivec2(16,0),int(0x81010400u),13);"
        "int old=imageAtomicAdd(dst,p,3);"
        "int added=imageAtomicMin(dst,p,17);"
        "int low=imageAtomicMax(dst,p,0x50000001);"
        "miss|=(added^(old+3))|(low^(old+3));"
        "miss|=imageAtomicAnd(dst,p,0x10ffffff)^0x50000001;"
        "miss|=imageAtomicOr(dst,p,0x0a00ff00)^0x10000001;"
        "miss|=imageAtomicXor(dst,p,int(0xff00ffffu))^0x1a00ff01;"
        "miss|=imageAtomicExchange(dst,p,old^int(0xdeadbeefu))^int(0xe50000feu);"
        "int ticket=imageAtomicAdd(dst,ivec2(0),1);"
        "int prior=imageAtomicCompSwap(dst,ivec2(3),int(0x81010f00u),int(imageLoad(a,p).r));"
        "color=uvec4(old,x|y|miss,uint(ticket)^(imageLoad(b,p).r|imageLoad(d,p).r),prior);}") :
        fragment_image_atomics ? snprintf(fs, sizeof(fs),
        "#version 320 es\nprecision highp int;"
        "layout(rgba32ui,binding=3) readonly uniform highp uimage2D a;"
        "layout(r32ui,binding=1) uniform highp uimage2D dst;"
        "layout(rgba32ui,binding=0) readonly uniform highp uimage2D b;"
        "layout(rgba32ui,binding=2) readonly uniform highp uimage2D d;"
        "layout(location=0) out uvec4 color;"
        "void main(){ivec2 p=ivec2(gl_FragCoord.xy)+ivec2(1);"
        "uint x=imageAtomicAdd(dst,ivec2(-1,p.y),7u);"
        "uint y=imageAtomicAdd(dst,ivec2(p.x,4),9u);"
        "uint miss=imageAtomicCompSwap(dst,ivec2(16,0),0x81010400u,13u);"
        "uint old=imageAtomicAdd(dst,p,3u);"
        "uint added=imageAtomicMin(dst,p,17u);"
        "uint low=imageAtomicMax(dst,p,0xf0000001u);"
        "miss|=(added^(old+3u))|(low^17u);"
        "miss|=imageAtomicAnd(dst,p,0x50ffffffu)^0xf0000001u;"
        "miss|=imageAtomicOr(dst,p,0x0a00ff00u)^0x50000001u;"
        "miss|=imageAtomicXor(dst,p,0xff00ffffu)^0x5a00ff01u;"
        "miss|=imageAtomicExchange(dst,p,old^0xdeadbeefu)^0xa50000feu;"
        "uint ticket=imageAtomicAdd(dst,ivec2(0),1u);"
        "uint prior=imageAtomicCompSwap(dst,ivec2(3),0x81010f00u,imageLoad(a,p).r);"
        "color=uvec4(old,x|y|miss,ticket^(imageLoad(b,p).r|imageLoad(d,p).r),prior);}") :
        layered ? snprintf(fs, sizeof(fs),
        "#version 320 es\nprecision highp int;"
        "layout(rgba32ui,binding=3) readonly uniform highp %s a;"
        "layout(rgba32ui,binding=1) writeonly uniform highp %s dst;"
        "layout(rgba32ui,binding=0) readonly uniform highp %s b;"
        "layout(rgba32ui,binding=2) readonly uniform highp %s d;"
        "layout(location=0) out uvec4 color;"
        "void main(){ivec2 p=ivec2(gl_FragCoord.xy)+ivec2(1);"
        "uvec4 first=imageLoad(a,ivec3(p,%u));"
        "uvec4 v=uvec4(first.r,imageLoad(b,ivec3(p,0)).g,imageLoad(d,ivec3(p,%u)).b,first.a);"
        "ivec2 q=p-ivec2(1);"
        "v+=imageLoad(a,ivec3(q,-1))|imageLoad(b,ivec3(q,%u))%s;"
        "imageStore(dst,ivec3(q,-1),v);imageStore(dst,ivec3(q,%u),v);"
        "%s%simageStore(dst,ivec3(p,%u),v);color=v;}", type, type, type, type,
        layers - 1, layers - 1, layers, cube ? "|imageLoad(d,ivec3(q,8))" : "", layers,
        cube ? "imageStore(dst,ivec3(q,8),v);" : "",
        cube ? "v.xy+=uvec2(imageSize(dst));" : "v.xyz+=uvec3(imageSize(dst));", layers - 1) :
        snprintf(fs, sizeof(fs),
        "#version %u es\nprecision highp int;"
        "layout(rgba32ui,binding=%u) readonly uniform highp uimage2D a;"
        "layout(rgba32ui,binding=%u) writeonly uniform highp uimage2D dst;"
        "layout(rgba32ui,binding=0) readonly uniform highp uimage2D b;"
        "layout(rgba32ui,binding=%u) readonly uniform highp uimage2D d;"
        "layout(location=0) out uvec4 color;"
        "void main(){ivec2 p=ivec2(gl_FragCoord.xy)+ivec2(1);uvec4 first=imageLoad(a,p);"
        "uvec4 v=uvec4(first.r,imageLoad(b,p).g,imageLoad(d,p).b,first.a);"
        "%simageStore(dst,p,v);color=v;}", robust ? 320u : 310u, units[3], units[1], units[2], robust ?
        /* OR before adding so nonzero missed loads cannot cancel each
         * other modulo 2^32. Keep the valid store after all four misses. */
        "uvec4 miss=imageLoad(a,ivec2(-1,p.y))|imageLoad(b,ivec2(4,p.y));"
        "miss|=imageLoad(d,ivec2(p.x-1,-1))|imageLoad(a,ivec2(p.x-1,4));v+=miss;"
        "imageStore(dst,ivec2(-1,p.y),v);imageStore(dst,ivec2(4,p.y),v);"
        "imageStore(dst,ivec2(p.x-1,-1),v);imageStore(dst,ivec2(p.x-1,4),v);"
        "v.xy+=uvec2(imageSize(dst));" :
        "v+=imageLoad(a,ivec2(-1,p.y));imageStore(dst,ivec2(4,p.y),v);");
    assert(length > 0 && (size_t)length < sizeof(fs));
    const GLuint program = link_gl_program(robust ?
        "#version 320 es\n in vec4 a0; void main(){gl_Position=a0;}" :
        "#version 310 es\n in vec4 a0; void main(){gl_Position=a0;}", fs, 1, NULL);
    glUseProgram(program);
    const char *names[] = {"b", "dst", "d", "a"};
    for (GLint i = 0; i < 4; ++i) {
        GLint binding = -1;
        const GLint location = glGetUniformLocation(program, names[i]);
        assert(location >= 0);
        glGetUniformiv(program, location, &binding);
        assert(binding == (GLint)units[i]);
    }
    assert(glGetError() == GL_NO_ERROR);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    barrier(GL_FRAMEBUFFER_BARRIER_BIT | GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_UPDATE_BARRIER_BIT |
            (combined_stores ? GL_BUFFER_UPDATE_BARRIER_BIT : 0));
    glFinish();
    assert(glGetError() == GL_NO_ERROR && sample_expected.submits == 1 && sample_expected.waits == 1);
    if (directory) {
        GLuint pixels[4][4];
        for (unsigned slot = 0; slot < count; ++slot) {
            glReadBuffer(targets[slot]);
            glReadPixels(0, 0, 2, 2, GL_RGBA_INTEGER, GL_UNSIGNED_INT, pixels);
            if (!combined_outputs) continue;
            GLuint expected[80], seen = 0;
            memset(expected, 0xa5, sizeof(expected));
            expected[64] = seeds[slot] + (combined_stores ? 4 : 0);
            for (unsigned i = 0; i < 4; ++i) {
                const unsigned p = 5 + (i & 1) + (i >> 1) * 4;
                const GLuint ticket = pixels[i][0] - texels[3][0][p][0];
                const unsigned units_by_component[] = {3, 0, 2, 3};
                if (combined_stores) {
                    const unsigned rank = ticket - seeds[slot];
                    assert(rank < 4 && !(seen & (1u << rank)));
                    seen |= 1u << rank;
                    if (!robust || (ticket & 3) < slot)
                        expected[65 + (ticket & 3)] = texels[units_by_component[slot]][0][p][slot];
                } else {
                    assert(ticket == seeds[slot]);
                }
                for (unsigned c = 0; c < 4; ++c)
                    assert(pixels[i][c] == texels[units_by_component[c]][0][p][c] + ticket);
            }
            if (combined_stores) {
                glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffers[slot]);
                const void *mapped = glMapBufferRange(GL_SHADER_STORAGE_BUFFER, 0, sizeof(expected), GL_MAP_READ_BIT);
                assert(seen == 15 && mapped && !memcmp(mapped, expected, sizeof(expected)));
                assert(glUnmapBuffer(GL_SHADER_STORAGE_BUFFER) && glGetError() == GL_NO_ERROR);
            }
        }
        glReadBuffer(GL_COLOR_ATTACHMENT0);
        assert(glGetError() == GL_NO_ERROR);
        const unsigned source[] = {3, 0, 2, 3};
        unsigned tickets = 0, winner = 0;
        for (unsigned i = 0; i < 4; ++i) {
            const unsigned p = 5 + (i & 1) + (i >> 1) * 4;
            if (float_exchange) {
                assert(pixels[i][0] == texels[1][0][p][0] && !pixels[i][1] && pixels[i][3] == 0x80000000u);
                texels[1][0][p][0] = (texels[0][0][p][0] | texels[2][0][p][0]) ^ 0xbe800000u;
                continue;
            }
            if (fragment_image_atomics) {
                assert(pixels[i][0] == texels[1][0][p][0] && pixels[i][1] == 0);
                const GLuint ticket = pixels[i][2] ^ (texels[0][0][p][0] | texels[2][0][p][0]);
                const GLuint rank = ticket - texels[1][0][0][0];
                assert(rank < 4 && !(tickets & (1u << rank)));
                tickets |= 1u << rank;
                if (pixels[i][3] == texels[1][0][15][0]) {
                    assert(!winner);
                    winner = texels[3][0][p][0];
                }
                texels[1][0][p][0] ^= 0xdeadbeefu;
                continue;
            }
            for (unsigned c = 0; c < 4; ++c) {
                const unsigned z = c == 1 ? 0 : layers - 1;
                const unsigned dimension = robust && !combined_outputs && c < 2 ? 4u : layered && !cube && c == 2 ? 2u : 0u;
                texels[1][layers - 1][p][c] = texels[source[c]][z][p][c] + dimension;
                if (!combined_outputs) assert(pixels[i][c] == texels[1][layers - 1][p][c]);
            }
        }
        if (volume) {
            memcpy(&guards[1][4], pixels, sizeof(pixels));
            for (unsigned level = 0; level < 3; ++level) {
                const unsigned side = 4u >> level;
                for (unsigned z = 0; z < side; ++z) {
                    GLuint result[16][4];
                    glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, colors[0], level, z);
                    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
                    glReadPixels(0, 0, side, side, GL_RGBA_INTEGER, GL_UNSIGNED_INT, result);
                    assert(glGetError() == GL_NO_ERROR &&
                           !memcmp(result, &guards[level][z * side * side], side * side * sizeof(result[0])));
                }
            }
        }
        if (float_exchange) {
            GLuint current = texels[1][0][0][0];
            unsigned seen = 0;
            for (unsigned step = 0; step < 4; ++step) {
                unsigned i = 0;
                while (i < 4 && pixels[i][2] != current) ++i;
                assert(i < 4 && !(seen & (1u << i)));
                seen |= 1u << i;
                current = texels[3][0][5 + (i & 1) + (i >> 1) * 4][0] ^ 0xbe800000u;
            }
            assert(seen == 15);
            texels[1][0][0][0] = current;
        } else if (fragment_image_atomics) {
            assert(tickets == 15 && winner);
            for (unsigned i = 0; i < 4; ++i)
                assert(pixels[i][3] == texels[1][0][15][0] || pixels[i][3] == winner);
            texels[1][0][0][0] += 4;
            texels[1][0][15][0] = winner;
        }
        for (unsigned i = 0; i < 4; ++i) {
            for (unsigned level = first_level; level < end_level; ++level) {
                for (unsigned z = 0; z < planes[level]; ++z) {
                    GLuint result[64][4];
                    const void *expected = level == 0 ? lower[i][z] : level == 1 ? texels[i][z] : upper[i][z];
                    const unsigned side = 8 >> level;
                    if (cube)
                        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                                               GL_TEXTURE_CUBE_MAP_POSITIVE_X + z, textures[i], level);
                    else if (layered)
                        glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, textures[i], level, z);
                    else
                        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, target, textures[i], level);
                    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
                    glReadPixels(0, 0, side, side, float_exchange && i == 1 ? GL_RGBA : GL_RGBA_INTEGER,
                                 float_exchange && i == 1 ? GL_FLOAT :
                                 signed_image_atomics && i == 1 ? GL_INT : GL_UNSIGNED_INT, result);
                    assert(glGetError() == GL_NO_ERROR &&
                           !memcmp(result, expected, side * side * sizeof(result[0])));
                }
            }
        }
    }
    for (unsigned i = 0; i < 4; ++i)
        bind_image(units[i], 0, 0, GL_FALSE, 0, GL_READ_ONLY, GL_RGBA32UI);
    glUseProgram(0);
    glDeleteProgram(program);
    glDeleteTextures(4, textures);
    glDeleteBuffers(1, &vertex);
    glDeleteFramebuffers(1, &framebuffer);
    if (volume) glDeleteTextures(1, colors);
    else glDeleteRenderbuffers(count, colors);
    if (combined_outputs) glDeleteBuffers(4, buffers);
    close_public_texture_context(&manager, context);
    assert(!compute_host_destroy(rendered_compute.host));
    printf("%s fragment %s %s\n", robust ? "Robust GLES 3.2" : "Default GLES 3.1",
           combined_stores ? "combined store" : combined_outputs ? "combined output" : "image",
           directory ? "readback passed." : "submission passed CPU preflight.");
    return 0;
}
