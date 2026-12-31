/* The GPU for programs of HarmonyOS on the Linux test machine (tools/linux-boot.sh): what kernel/gpu_apple.m does with the iPhone's GPU, done
 * with the machine's own EGL and OpenGL ES (Mesa, drawing on the processor: EGL_PLATFORM=surfaceless). Only for trying things without an iPhone;
 * it copies where the iPhone shares memory. Programs' graphics driver is the same (gpu/), so every call arrives here with its arguments as they
 * are, and on Linux the host's library takes them in the same way. */
#if defined(__linux__) && !defined(__APPLE__)
#include "kernel.h"
#include "../gpu/gpu.h"
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>

typedef unsigned int GLenum, GLuint, GLbitfield; typedef int GLint, GLsizei; typedef unsigned char GLboolean; typedef char GLchar; typedef void *EGLDisplay, *EGLContext, *EGLConfig;
enum { TEX2D = 0x0DE1, EXTERNAL = 0x8D65, EXTERNAL_BOUND = 0x8D67, FRAMEBUFFER = 0x8D40, READ_FB = 0x8CA8, DRAW_FB = 0x8CA9, READ_FB_BINDING = 0x8CAA, DRAW_FB_BINDING = 0x8CA6,
       COLOR0 = 0x8CE0, DEPTH_STENCIL_ATT = 0x821A, RGBA = 0x1908, BGRA = 0x80E1, UBYTE = 0x1401, RGBA8 = 0x8058, D24S8 = 0x88F0, RENDERBUFFER = 0x8D41, TEXTURE0 = 0x84C0,
       MIN_FILTER = 0x2801, MAG_FILTER = 0x2800, LINEAR = 0x2601, NEAREST = 0x2600, WRAP_S = 0x2802, WRAP_T = 0x2803, CLAMP = 0x812F, SWIZZLE_R = 0x8E42, SWIZZLE_B = 0x8E44,
       RED = 0x1903, BLUE = 0x1905, TEX_BINDING_2D = 0x8069, ACTIVE_TEXTURE = 0x84E0, UNPACK_ROW_LENGTH = 0x0CF2, UNPACK_ALIGNMENT = 0x0CF5, UNPACK_BUFFER_BINDING = 0x88EF,
       PIXEL_UNPACK = 0x88EC, PACK_BUFFER_BINDING = 0x88ED, PIXEL_PACK = 0x88EB, PACK_ROW_LENGTH = 0x0D02, PACK_ALIGNMENT = 0x0D05, UNPACK_SKIP_ROWS = 0x0CF3, UNPACK_SKIP_PIXELS = 0x0CF4,
       BACK = 0x0405, COLOR = 0x1800, DEPTH = 0x1801, STENCIL = 0x1802, DEPTH_ATT = 0x8D00, STENCIL_ATT = 0x8D20, VERSION = 0x1F02, SL_VERSION = 0x8B8C };

static const struct { const char *name, *stack; } names[] = {
#define GL(n, s) { #n, s },
#include "../gpu/names.h"
#undef GL
};
static void *functions[LEN(names)];
static struct { char comm[16]; uint64_t n; } drew[32]; static k_lock drew_l = K_LOCK_INIT;
static struct { _Atomic uint64_t since; uint64_t nr; int tid; char comm[16]; } inside[64];

/* ---- the host's EGL and OpenGL ES ---- */
static void *(*egl_proc)(const char *);
static EGLDisplay display; static EGLConfig config;
static EGLContext (*eglCreateContext_)(EGLDisplay, EGLConfig, EGLContext, const int *);
static unsigned (*eglMakeCurrent_)(EGLDisplay, void *, void *, EGLContext);
static unsigned (*eglDestroyContext_)(EGLDisplay, EGLContext);
#define H(r, n, ...) static r (*n)(__VA_ARGS__)
H(void, glBindFramebuffer, GLenum, GLuint); H(void, glGenFramebuffers, GLsizei, GLuint *); H(void, glDeleteFramebuffers, GLsizei, const GLuint *); H(void, glFramebufferTexture2D, GLenum, GLenum, GLenum, GLuint, GLint);
H(void, glFramebufferRenderbuffer, GLenum, GLenum, GLenum, GLuint); H(GLenum, glCheckFramebufferStatus, GLenum); H(void, glGenTextures, GLsizei, GLuint *); H(void, glDeleteTextures, GLsizei, const GLuint *);
H(void, glBindTexture, GLenum, GLuint); H(void, glTexStorage2D, GLenum, GLsizei, GLenum, GLsizei, GLsizei); H(void, glTexImage2D, GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *);
H(void, glTexParameteri, GLenum, GLenum, GLint); H(void, glGenRenderbuffers, GLsizei, GLuint *); H(void, glBindRenderbuffer, GLenum, GLuint); H(void, glRenderbufferStorage, GLenum, GLenum, GLsizei, GLsizei);
H(void, glDeleteRenderbuffers, GLsizei, const GLuint *); H(void, glGetIntegerv, GLenum, GLint *); H(void, glActiveTexture, GLenum); H(void, glReadPixels, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *);
H(void, glPixelStorei, GLenum, GLint); H(void, glBindBuffer, GLenum, GLuint); H(void, glFlush, void); H(void, glFinish, void); H(GLenum, glGetError, void); H(void, glViewport, GLint, GLint, GLsizei, GLsizei);
H(void, glShaderSource, GLuint, GLsizei, const GLchar *const *, const GLint *); H(void, glCompileShader, GLuint); H(void, glGetShaderiv, GLuint, GLenum, GLint *); H(void, glGetShaderInfoLog, GLuint, GLsizei, GLsizei *, GLchar *);
H(void, glLinkProgram, GLuint); H(void, glGetProgramiv, GLuint, GLenum, GLint *); H(void, glGetProgramInfoLog, GLuint, GLsizei, GLsizei *, GLchar *); H(void, glDrawBuffers, GLsizei, const GLenum *);
H(void, glReadBuffer, GLenum); H(void, glInvalidateFramebuffer, GLenum, GLsizei, const GLenum *); H(void, glGetFramebufferAttachmentParameteriv, GLenum, GLenum, GLenum, GLint *);
H(const unsigned char *, glGetString, GLenum); H(const unsigned char *, glGetStringi, GLenum, GLuint); H(void, glUseProgram, GLuint); H(void, glDrawArrays, GLenum, GLint, GLsizei); H(void, glDrawElements, GLenum, GLsizei, GLenum, const void *);
H(GLint, glGetUniformLocation, GLuint, const GLchar *); H(void, glGetUniformiv, GLuint, GLint, GLint *); H(void, glGetAttachedShaders, GLuint, GLsizei, GLsizei *, GLuint *);
H(void, glDrawRangeElements, GLenum, GLuint, GLuint, GLsizei, GLenum, const void *); H(void, glDrawArraysInstanced, GLenum, GLint, GLsizei, GLsizei); H(void, glDrawElementsInstanced, GLenum, GLsizei, GLenum, const void *, GLsizei);
H(void, glTexParameteriv, GLenum, GLenum, const GLint *); H(void, glTexParameterf, GLenum, GLenum, float); H(void, glTexParameterfv, GLenum, GLenum, const float *); H(void, glGetTexParameteriv, GLenum, GLenum, GLint *);
H(void, glGenerateMipmap, GLenum); H(void, glTexSubImage2D, GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void *); H(void, glCopyTexSubImage2D, GLenum, GLint, GLint, GLint, GLint, GLint, GLsizei, GLsizei);
#undef H
static bool host(void) {
    static int state;                       /* 0 not yet, 1 there, -1 not there */
    static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&m);
    if (!state) {
        state = -1;
        void *l = dlopen("libEGL.so.1", RTLD_NOW | RTLD_GLOBAL);
        if (l && (egl_proc = (void *(*)(const char *))dlsym(l, "eglGetProcAddress"))) {
            EGLDisplay (*get)(GLenum, void *, const intptr_t *) = egl_proc("eglGetPlatformDisplay");
            unsigned (*init)(EGLDisplay, int *, int *) = egl_proc("eglInitialize"), (*bind)(GLenum) = egl_proc("eglBindAPI");
            unsigned (*choose)(EGLDisplay, const int *, EGLConfig *, int, int *) = egl_proc("eglChooseConfig");
            eglCreateContext_ = egl_proc("eglCreateContext"), eglMakeCurrent_ = egl_proc("eglMakeCurrent"), eglDestroyContext_ = egl_proc("eglDestroyContext");
            int ma, mi, n = 0; const int want[] = { 0x3040, 0x40, 0x3038 };          /* EGL_RENDERABLE_TYPE: ES3 */
            if (get && (display = get(0x31DD, NULL, NULL)) && init(display, &ma, &mi) && bind(0x30A0) && choose(display, want, &config, 1, &n)) {
#define L(n) n = egl_proc(#n)
                L(glBindFramebuffer); L(glGenFramebuffers); L(glDeleteFramebuffers); L(glFramebufferTexture2D); L(glFramebufferRenderbuffer); L(glCheckFramebufferStatus); L(glGenTextures);
                L(glDeleteTextures); L(glBindTexture); L(glTexStorage2D); L(glTexImage2D); L(glTexParameteri); L(glGenRenderbuffers); L(glBindRenderbuffer); L(glRenderbufferStorage);
                L(glDeleteRenderbuffers); L(glGetIntegerv); L(glActiveTexture); L(glReadPixels); L(glPixelStorei); L(glBindBuffer); L(glFlush); L(glFinish); L(glGetError); L(glViewport);
                L(glShaderSource); L(glCompileShader); L(glGetShaderiv); L(glGetShaderInfoLog); L(glLinkProgram); L(glGetProgramiv); L(glGetProgramInfoLog); L(glDrawBuffers); L(glReadBuffer);
                L(glInvalidateFramebuffer); L(glGetFramebufferAttachmentParameteriv); L(glGetString); L(glGetStringi); L(glUseProgram); L(glDrawArrays); L(glDrawElements); L(glGetUniformLocation);
                L(glGetUniformiv); L(glGetAttachedShaders); L(glDrawRangeElements); L(glDrawArraysInstanced); L(glDrawElementsInstanced); L(glTexParameteriv); L(glTexParameterf);
                L(glTexParameterfv); L(glGetTexParameteriv); L(glGenerateMipmap); L(glTexSubImage2D); L(glCopyTexSubImage2D);
#undef L
                state = 1;
                k_say("gpu: the machine's own OpenGL ES: %s", (const char *)((const char *(*)(EGLDisplay, int))egl_proc("eglQueryString"))(display, 0x3054));
            }
        }
        if (state < 0) k_say("gpu: no OpenGL ES on this machine (libEGL.so.1 with EGL_PLATFORM=surfaceless): programs draw nothing");
    }
    pthread_mutex_unlock(&m);
    return state > 0;
}

/* ---- what programs made: numbered things ---- */
typedef struct group group;
typedef struct { int kind; int owner; } thing_head;
enum { K_CONTEXT = 1, K_SURFACE, K_IMAGE, UNITS = 32, MAXT = 65536 };
typedef struct { k_file *held; int w, h, stride; bool swapped; int video; } image;      /* video: HarmonyOS' format 24-27 (YUV 4:2:0), as gpu_apple.m paints it */
typedef struct tex_image { GLuint tex; image *i; struct tex_image *next; } tex_image;
typedef struct names_of { GLuint id; char *list; struct names_of *next; } names_of;       /* external samplers of a shader or program, "a b " */
struct group { int refs; pthread_mutex_t m; tex_image *images; names_of *shaders, *programs; };
typedef struct { thing_head h; EGLContext gl; group *g; GLuint plain[UNITS], external[UNITS]; int unit, externals; bool shown[UNITS]; GLuint program; const char *samplers; } context;
typedef struct { thing_head h; int w, h_, bits; GLuint fbo, color, depth; context *made; group *g; } surface;
typedef struct { thing_head h; image i; } imagething;
static void *things[MAXT]; static int next_thing = 1; static pthread_mutex_t things_m = PTHREAD_MUTEX_INITIALIZER;
static int64_t keep(void *x) {
    pthread_mutex_lock(&things_m);
    int64_t n = -L_ENOMEM;
    for (int k = 0; k < MAXT; k++) { int i = (next_thing + k) % MAXT; if (i && !things[i]) { things[i] = x, n = i, next_thing = i + 1; break; } }
    pthread_mutex_unlock(&things_m);
    return n;
}
static void *thing(uint64_t n, int kind) { pthread_mutex_lock(&things_m); thing_head *x = n && n < MAXT ? things[n] : NULL; pthread_mutex_unlock(&things_m); return x && x->kind == kind ? x : NULL; }
static void *drop_thing(uint64_t n) { pthread_mutex_lock(&things_m); void *x = n && n < MAXT ? things[n] : NULL; if (x) things[n] = NULL; pthread_mutex_unlock(&things_m); return x; }

static __thread context *cur; static __thread surface *cur_s;
static const char *names_find(names_of *l, GLuint id) { for (; l; l = l->next) if (l->id == id) return l->list; return NULL; }
static void names_set(names_of **l, GLuint id, char *list) {
    for (names_of **p = l; *p; p = &(*p)->next) if ((*p)->id == id) { names_of *o = *p; *p = o->next; free(o->list), free(o); break; }
    if (list) { names_of *n = malloc(sizeof *n); n->id = id, n->list = list, n->next = *l, *l = n; }
}
static image *image_of_tex(group *g, GLuint t) { for (tex_image *x = g->images; x; x = x->next) if (x->tex == t) return x->i; return NULL; }
static void image_set(group *g, GLuint t, image *i) {
    for (tex_image **p = &g->images; *p; p = &(*p)->next) if ((*p)->tex == t) { tex_image *o = *p; *p = o->next; free(o); break; }
    if (i) { tex_image *n = malloc(sizeof *n); n->tex = t, n->i = i, n->next = g->images, g->images = n; }
}

/* ---- framebuffer 0 is the surface's own ---- */
static GLuint surface_fbo(void) {
    surface *s = cur_s; context *c = cur;
    if (!s || !c) return 0;
    if (s->made == c && s->fbo) return s->fbo;
    GLint old, old_r, tex;
    glGetIntegerv(DRAW_FB_BINDING, &old), glGetIntegerv(READ_FB_BINDING, &old_r);
    if (s->g != c->g) s->color = s->depth = 0, s->g = c->g;
    if (!s->color) {
        glGetIntegerv(TEX_BINDING_2D, &tex);
        glGenTextures(1, &s->color), glBindTexture(TEX2D, s->color);
        glTexStorage2D(TEX2D, 1, RGBA8, s->w, s->h_);
        glTexParameteri(TEX2D, MIN_FILTER, NEAREST), glTexParameteri(TEX2D, MAG_FILTER, NEAREST);
        glBindTexture(TEX2D, (GLuint)tex);
        if (s->bits) { GLint rb; glGetIntegerv(0x8CA7, &rb); glGenRenderbuffers(1, &s->depth); glBindRenderbuffer(RENDERBUFFER, s->depth); glRenderbufferStorage(RENDERBUFFER, D24S8, s->w, s->h_); glBindRenderbuffer(RENDERBUFFER, (GLuint)rb); }
    }
    glGenFramebuffers(1, &s->fbo), glBindFramebuffer(FRAMEBUFFER, s->fbo);
    glFramebufferTexture2D(FRAMEBUFFER, COLOR0, TEX2D, s->color, 0);
    if (s->depth) glFramebufferRenderbuffer(FRAMEBUFFER, DEPTH_STENCIL_ATT, RENDERBUFFER, s->depth);
    GLenum ok = glCheckFramebufferStatus(FRAMEBUFFER);
    if (ok != 0x8CD5) k_say("gpu: a surface of %dx%d is not complete: %#x", s->w, s->h_, ok);
    glBindFramebuffer(DRAW_FB, (GLuint)old), glBindFramebuffer(READ_FB, (GLuint)old_r);
    s->made = c;
    return s->fbo;
}
static void my_BindFramebuffer(GLenum target, GLuint f) { glBindFramebuffer(target, f ? f : surface_fbo()); }
static bool on_surface(GLenum target) { GLint f; glGetIntegerv(target == READ_FB ? READ_FB_BINDING : DRAW_FB_BINDING, &f); return cur_s && (GLuint)f == cur_s->fbo; }
static GLenum part(GLenum a) { return a == COLOR || a == BACK ? COLOR0 : a == DEPTH ? DEPTH_ATT : a == STENCIL ? STENCIL_ATT : a; }
static void my_DrawBuffers(GLsizei n, const GLenum *b) { GLenum v[16]; bool ours = on_surface(DRAW_FB); for (int i = 0; i < n && i < 16; i++) v[i] = ours ? part(b[i]) : b[i]; glDrawBuffers(MIN(n, 16), v); }
static void my_ReadBuffer(GLenum b) { glReadBuffer(b == BACK && on_surface(READ_FB) ? COLOR0 : b); }
static void my_InvalidateFramebuffer(GLenum target, GLsizei n, const GLenum *a) { GLenum v[16]; if (on_surface(target)) return; for (int i = 0; i < n && i < 16; i++) v[i] = part(a[i]); glInvalidateFramebuffer(target, MIN(n, 16), v); }
static void my_InvalidateSubFramebuffer(GLenum target, GLsizei n, const GLenum *a, GLint x, GLint y, GLsizei w, GLsizei h) { my_InvalidateFramebuffer(target, n, a); }
static void my_GetFramebufferAttachmentParameteriv(GLenum target, GLenum a, GLenum what, GLint *v) { glGetFramebufferAttachmentParameteriv(target, part(a), what, v); }

/* ---- buffers of the system as textures: copied in whenever they are bound, since they change under the same name ---- */
/* A video's picture (brightness first, colours after it) made into four bytes a point, as gpu_apple.m's painter does on the GPU */
static uint8_t *yuv_points(const image *i, const uint8_t *p) {
    int w = i->w, h = i->h, st = i->stride, hh = (h + 1) & ~1; bool planar = i->video >= 26, vfirst = i->video & 1, hd = h >= 720 || w >= 1280;
    uint64_t need = planar ? (uint64_t)st * hh * 2 : (uint64_t)st * hh * 3 / 2;
    if (w <= 0 || h <= 0 || st < w || need > i->held->size) return NULL;
    uint8_t *o = malloc((size_t)w * (size_t)h * 4); if (!o) return NULL;
    const uint8_t *c0 = p + (uint64_t)st * hh;
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        int a, b, hx = x / 2, hy = y / 2;
        if (!planar) { const uint8_t *q = c0 + (uint64_t)hy * st + hx * 2; a = q[0], b = q[1]; }
        else { const uint8_t *q = c0 + (uint64_t)hy * (st / 2) + hx; a = q[0], b = q[(uint64_t)(st / 2) * ((h + 1) / 2)]; }
        float Y = (p[(uint64_t)y * st + x] - 16) / 219.0f, U = ((vfirst ? b : a) - 128) / 224.0f, V = ((vfirst ? a : b) - 128) / 224.0f;
        float R = hd ? Y + 1.5748f * V : Y + 1.402f * V, G = hd ? Y - 0.1873f * U - 0.4681f * V : Y - 0.3441f * U - 0.7141f * V, B = hd ? Y + 1.8556f * U : Y + 1.772f * U;
        uint8_t *d = o + ((size_t)y * w + x) * 4;
        d[0] = (uint8_t)(MIN(MAX(R, 0.0f), 1.0f) * 255), d[1] = (uint8_t)(MIN(MAX(G, 0.0f), 1.0f) * 255), d[2] = (uint8_t)(MIN(MAX(B, 0.0f), 1.0f) * 255), d[3] = 255;
    }
    return o;
}
static void upload(image *i) {
    const uint8_t *p = k_shm_memory(i->held);
    if (!p) return;
    if (i->video) {                         /* before: read as four bytes a point, past the end of the buffer -> Mesa crashed (boot16H/I, the boot video) */
        uint8_t *o = yuv_points(i, p);
        static _Atomic int told;
        if (atomic_fetch_add(&told, 1) < 5) k_say("gpu: a picture of a video, %dx%d of kind %d, %d a line: %s", i->w, i->h, i->video, i->stride, o ? "painted" : "does not fit its buffer");
        GLint row, align, unpack; glGetIntegerv(UNPACK_ROW_LENGTH, &row), glGetIntegerv(UNPACK_ALIGNMENT, &align), glGetIntegerv(UNPACK_BUFFER_BINDING, &unpack);
        glBindBuffer(PIXEL_UNPACK, 0), glPixelStorei(UNPACK_ROW_LENGTH, 0), glPixelStorei(UNPACK_ALIGNMENT, 4);
        glTexImage2D(TEX2D, 0, RGBA, o ? i->w : 1, o ? i->h : 1, 0, RGBA, UBYTE, o ? o : (const uint8_t[4]){ 0, 0, 0, 255 });
        glTexParameteri(TEX2D, SWIZZLE_R, RED), glTexParameteri(TEX2D, SWIZZLE_B, BLUE);
        glBindBuffer(PIXEL_UNPACK, (GLuint)unpack), glPixelStorei(UNPACK_ROW_LENGTH, row), glPixelStorei(UNPACK_ALIGNMENT, align);
        free(o);
        return;
    }
    if ((uint64_t)i->stride * (uint64_t)i->h > i->held->size || i->stride < i->w * 4) { k_say("gpu: a buffer of %dx%d, %d a line, is bigger than its memory", i->w, i->h, i->stride); return; }
    GLint row, align, unpack, rows, pixels;
    glGetIntegerv(UNPACK_ROW_LENGTH, &row), glGetIntegerv(UNPACK_ALIGNMENT, &align), glGetIntegerv(UNPACK_BUFFER_BINDING, &unpack), glGetIntegerv(UNPACK_SKIP_ROWS, &rows), glGetIntegerv(UNPACK_SKIP_PIXELS, &pixels);
    glBindBuffer(PIXEL_UNPACK, 0), glPixelStorei(UNPACK_ROW_LENGTH, i->stride / 4), glPixelStorei(UNPACK_ALIGNMENT, 4), glPixelStorei(UNPACK_SKIP_ROWS, 0), glPixelStorei(UNPACK_SKIP_PIXELS, 0);
    glTexImage2D(TEX2D, 0, RGBA, i->w, i->h, 0, RGBA, UBYTE, p);
    glTexParameteri(TEX2D, SWIZZLE_R, i->swapped ? RED : BLUE), glTexParameteri(TEX2D, SWIZZLE_B, i->swapped ? BLUE : RED);
    glBindBuffer(PIXEL_UNPACK, (GLuint)unpack), glPixelStorei(UNPACK_ROW_LENGTH, row), glPixelStorei(UNPACK_ALIGNMENT, align), glPixelStorei(UNPACK_SKIP_ROWS, rows), glPixelStorei(UNPACK_SKIP_PIXELS, pixels);
}
static void show_unit(context *c, int u, bool external) {
    if (c->shown[u] == external) return;
    glActiveTexture(TEXTURE0 + (GLenum)u), glBindTexture(TEX2D, external ? c->external[u] : c->plain[u]), glActiveTexture(TEXTURE0 + (GLenum)c->unit);
    c->shown[u] = external;
}
static void settle(void) {
    context *c = cur;
    if (!c || !c->externals) return;
    uint32_t want = 0; char n[128];
    for (const char *s = c->samplers; s && *s;) {
        int k = 0; while (*s && *s != ' ' && k < 127) n[k++] = *s++; n[k] = 0; while (*s == ' ') s++;
        GLint at = glGetUniformLocation(c->program, n), u = -1;
        if (at >= 0) glGetUniformiv(c->program, at, &u);
        if (u >= 0 && u < UNITS) want |= 1u << u;
    }
    for (int u = 0; u < UNITS; u++) if (c->external[u]) show_unit(c, u, want >> u & 1);
}
static void my_ActiveTexture(GLenum t) { context *c = cur; if (c && t - TEXTURE0 < UNITS) c->unit = (int)(t - TEXTURE0); glActiveTexture(t); }
static void my_BindTexture(GLenum target, GLuint t) {
    context *c = cur;
    if (!c || (target != TEX2D && target != EXTERNAL)) { glBindTexture(target, t); return; }
    int u = c->unit;
    if (target == TEX2D) c->plain[u] = t, c->shown[u] = false;
    else { c->externals += !!t - !!c->external[u]; c->external[u] = t, c->shown[u] = t != 0; if (!t) t = c->plain[u]; }
    glBindTexture(TEX2D, t);
    pthread_mutex_lock(&c->g->m); image *i = t ? image_of_tex(c->g, t) : NULL; pthread_mutex_unlock(&c->g->m);
    if (i) upload(i);
}
static GLenum target_of(GLenum target) { context *c = cur; if (c && (target == TEX2D || target == EXTERNAL) && c->external[c->unit]) show_unit(c, c->unit, target == EXTERNAL); return target == EXTERNAL ? TEX2D : target; }
static void my_TexParameteri(GLenum target, GLenum p, GLint v) { if (p == 0x8E46) return; glTexParameteri(target_of(target), p, v); }
static void my_TexParameteriv(GLenum target, GLenum p, const GLint *v) { if (p == 0x8E46) return; glTexParameteri(target_of(target), p, v[0]); }
static void my_TexParameterf(GLenum target, GLenum p, float v) { glTexParameterf(target_of(target), p, v); }
static void my_TexParameterfv(GLenum target, GLenum p, const float *v) { glTexParameterfv(target_of(target), p, v); }
static void my_GetTexParameteriv(GLenum target, GLenum p, GLint *v) { glGetTexParameteriv(target_of(target), p, v); }
static void my_GenerateMipmap(GLenum target) { glGenerateMipmap(target_of(target)); }
static void my_TexImage2D(GLenum t, GLint l, GLint i, GLsizei w, GLsizei h, GLint b, GLenum f, GLenum y, const void *p) { if (f == BGRA) i = BGRA; glTexImage2D(target_of(t), l, i, w, h, b, f, y, p); }
static void my_TexSubImage2D(GLenum t, GLint l, GLint x, GLint y, GLsizei w, GLsizei h, GLenum f, GLenum k, const void *p) { glTexSubImage2D(target_of(t), l, x, y, w, h, f, k, p); }
static void my_TexStorage2D(GLenum t, GLsizei n, GLenum f, GLsizei w, GLsizei h) { glTexStorage2D(target_of(t), n, f == 0x93A1 ? RGBA8 : f, w, h); }
static void my_CopyTexSubImage2D(GLenum t, GLint l, GLint a, GLint b, GLint x, GLint y, GLsizei w, GLsizei h) { glCopyTexSubImage2D(target_of(t), l, a, b, x, y, w, h); }
static void my_FramebufferTexture2D(GLenum target, GLenum a, GLenum t, GLuint n, GLint l) { glFramebufferTexture2D(target, a, t == EXTERNAL ? TEX2D : t, n, l); }
static void my_DeleteTextures(GLsizei n, const GLuint *t) {
    context *c = cur;
    for (int i = 0; c && i < n; i++) if (t[i]) {
        for (int u = 0; u < UNITS; u++) { if (c->plain[u] == t[i]) c->plain[u] = 0; if (c->external[u] == t[i]) c->external[u] = 0, c->externals--, c->shown[u] = false; }
        pthread_mutex_lock(&c->g->m); image_set(c->g, t[i], NULL); pthread_mutex_unlock(&c->g->m);
    }
    glDeleteTextures(n, t);
}
static void my_ImageTexture(GLenum target, void *n) {
    context *c = cur; imagething *x = thing((uint64_t)n, K_IMAGE);
    if (!c || !x) return;
    target_of(target);
    GLuint t = target == EXTERNAL ? c->external[c->unit] : c->plain[c->unit];
    upload(&x->i);
    glTexParameteri(TEX2D, MIN_FILTER, LINEAR), glTexParameteri(TEX2D, WRAP_S, CLAMP), glTexParameteri(TEX2D, WRAP_T, CLAMP);
    pthread_mutex_lock(&c->g->m); image_set(c->g, t, &x->i); pthread_mutex_unlock(&c->g->m);
}

/* ---- shaders: samplerExternalOES becomes sampler2D, as on the iPhone ---- */
static char *replace_all(char *s, const char *a, const char *b) {
    size_t la = strlen(a), lb = strlen(b);
    for (char *p = strstr(s, a); p; p = strstr(p + lb, a)) {
        size_t at = (size_t)(p - s), n = strlen(s);
        if (lb > la) { s = realloc(s, n + lb - la + 1); p = s + at; }
        memmove(p + lb, p + la, n - at - la + 1), memcpy(p, b, lb);
    }
    return s;
}
static void my_ShaderSource(GLuint shader, GLsizei n, const GLchar *const *text, const GLint *length) {
    size_t total = 1; for (int i = 0; i < n; i++) total += length && length[i] >= 0 ? (size_t)length[i] : strlen(text[i]);
    char *s = malloc(total); size_t at = 0;
    for (int i = 0; i < n; i++) { size_t k = length && length[i] >= 0 ? (size_t)length[i] : strlen(text[i]); memcpy(s + at, text[i], k), at += k; }
    s[at] = 0;
    char *external = NULL; size_t en = 0;
    for (char *p = strstr(s, "samplerExternalOES"); p; p = strstr(p + 1, "samplerExternalOES")) {
        char *q = p + 18; while (*q == ' ' || *q == '\t') q++;
        char *e = q; while ((*e >= 'a' && *e <= 'z') || (*e >= 'A' && *e <= 'Z') || (*e >= '0' && *e <= '9') || *e == '_') e++;
        if (e > q) { external = realloc(external, en + (size_t)(e - q) + 2); memcpy(external + en, q, (size_t)(e - q)), en += (size_t)(e - q); external[en++] = ' '; external[en] = 0; }
    }
    if (external) {
        s = replace_all(s, "samplerExternalOES", "sampler2D");
        for (char *p = strstr(s, "#extension GL_OES_EGL_image_external"); p; p = strstr(p, "#extension GL_OES_EGL_image_external")) { char *e = strchr(p, '\n'); memset(p, ' ', e ? (size_t)(e - p) : strlen(p)); }
    }
    context *c = cur;
    if (c) { pthread_mutex_lock(&c->g->m); names_set(&c->g->shaders, shader, external); pthread_mutex_unlock(&c->g->m); } else free(external);
    const char *one = s;
    glShaderSource(shader, 1, &one, NULL);
    free(s);
}
static void my_CompileShader(GLuint shader) {
    glCompileShader(shader);
    GLint ok; glGetShaderiv(shader, 0x8B81, &ok);
    if (!ok) { static _Atomic int told; char why[600] = ""; glGetShaderInfoLog(shader, sizeof why, NULL, why); if (atomic_fetch_add(&told, 1) < 30) k_say("gpu: a shader does not compile: %s", why); }
}
static void my_LinkProgram(GLuint program) {
    context *c = cur;
    if (c) {
        GLuint s[8]; GLsizei n = 0; size_t len = 1; char *all = NULL;
        glGetAttachedShaders(program, 8, &n, s);
        pthread_mutex_lock(&c->g->m);
        for (int i = 0; i < n; i++) { const char *l = names_find(c->g->shaders, s[i]); if (l) { all = realloc(all, len + strlen(l)); if (len == 1) all[0] = 0; strcat(all, l); len += strlen(l); } }
        names_set(&c->g->programs, program, all);
        pthread_mutex_unlock(&c->g->m);
        c->program = 0, c->samplers = NULL;
    }
    glLinkProgram(program);
    GLint ok; glGetProgramiv(program, 0x8B82, &ok);
    if (!ok) { static _Atomic int told; char why[600] = ""; glGetProgramInfoLog(program, sizeof why, NULL, why); if (atomic_fetch_add(&told, 1) < 30) k_say("gpu: a program does not link: %s", why); }
}
static void my_UseProgram(GLuint p) {
    context *c = cur;
    glUseProgram(p);
    if (!c || c->program == p) return;
    c->program = p;
    pthread_mutex_lock(&c->g->m); c->samplers = names_find(c->g->programs, p); pthread_mutex_unlock(&c->g->m);
}
static void my_DrawArrays(GLenum m, GLint a, GLsizei n) { settle(); glDrawArrays(m, a, n); }
static void my_DrawElements(GLenum m, GLsizei n, GLenum t, const void *p) { settle(); glDrawElements(m, n, t, p); }
static void my_DrawRangeElements(GLenum m, GLuint a, GLuint b, GLsizei n, GLenum t, const void *p) { settle(); glDrawRangeElements(m, a, b, n, t, p); }
static void my_DrawArraysInstanced(GLenum m, GLint a, GLsizei n, GLsizei i) { settle(); glDrawArraysInstanced(m, a, n, i); }
static void my_DrawElementsInstanced(GLenum m, GLsizei n, GLenum t, const void *p, GLsizei i) { settle(); glDrawElementsInstanced(m, n, t, p, i); }
/* What the iPhone offers (gpu_apple.m: OpenGL ES 3.0, Apple's extensions): the Linux machine answers the same, so what works here works there.
 * Mesa's own 3.2 and extensions such as KHR_debug or tessellation would make Skia look for functions that the driver (gpu/names.h) and the iPhone
 * do not have, and its GPU context would not be made (render_service: no GPUContext, then a null HgmRenderContext). */
static const char *const offered[] = { "GL_EXT_color_buffer_half_float", "GL_EXT_color_buffer_float", "GL_EXT_texture_filter_anisotropic", "GL_EXT_read_format_bgra",
    "GL_EXT_texture_format_BGRA8888", "GL_OES_texture_float_linear", "GL_OES_texture_half_float_linear", "GL_EXT_texture_rg", "GL_OES_rgb8_rgba8", "GL_OES_depth24",
    "GL_OES_packed_depth_stencil", "GL_OES_standard_derivatives", "GL_EXT_sRGB", "GL_EXT_shadow_samplers", "GL_EXT_occlusion_query_boolean", "GL_EXT_debug_label",
    "GL_EXT_debug_marker", "GL_EXT_discard_framebuffer", "GL_OES_element_index_uint", "GL_OES_texture_npot", "GL_EXT_texture_storage" };
static const char *const ours[] = { "GL_OES_EGL_image", "GL_OES_EGL_image_external", "GL_OES_EGL_image_external_essl3" };
static const char **ext_list; static int ext_n; static char *ext_all;
static void extensions(void) {
    if (ext_list) return;
    const char **l = calloc(LEN(offered) + LEN(ours) + 1, sizeof *l); int n = 0; size_t len = 1;
    GLint have = 0; glGetIntegerv(0x821D, &have);
    for (GLint i = 0; i < have; i++) {
        const char *e = (const char *)glGetStringi(0x1F03, (GLuint)i);
        for (size_t k = 0; e && k < LEN(offered); k++) if (!strcmp(e, offered[k])) { l[n++] = offered[k]; break; }
    }
    for (size_t k = 0; k < LEN(ours); k++) l[n++] = ours[k];
    for (int i = 0; i < n; i++) len += strlen(l[i]) + 1;
    char *all = calloc(1, len); for (int i = 0; i < n; i++) { if (i) strcat(all, " "); strcat(all, l[i]); }
    ext_all = all, ext_n = n, ext_list = l;
}
static const unsigned char *my_GetString(GLenum what) {
    if (what == VERSION) return (const unsigned char *)"OpenGL ES 3.0 Harbor";
    if (what == SL_VERSION) return (const unsigned char *)"OpenGL ES GLSL ES 3.00";
    if (what == 0x1F03) { extensions(); return (const unsigned char *)ext_all; }
    return glGetString(what);
}
static const unsigned char *my_GetStringi(GLenum what, GLuint i) {
    if (what != 0x1F03) return glGetStringi(what, i);
    extensions();
    return i < (GLuint)ext_n ? (const unsigned char *)ext_list[i] : NULL;
}
static void my_GetIntegerv(GLenum what, GLint *v) {
    context *c = cur;
    switch (what) {
    case EXTERNAL_BOUND: *v = c ? (GLint)c->external[c->unit] : 0; return;
    case TEX_BINDING_2D: *v = c ? (GLint)c->plain[c->unit] : 0; return;
    }
    if (what == 0x821D) { extensions(); *v = ext_n; return; }     /* GL_NUM_EXTENSIONS */
    glGetIntegerv(what, v);
    if ((what == DRAW_FB_BINDING || what == READ_FB_BINDING) && cur_s && (GLuint)*v == cur_s->fbo) *v = 0;
}
static void none(void) { }
static const void *const mine[][2] = {
#define MY(n) { "gl" #n, (void *)my_##n }
    MY(BindFramebuffer), MY(DrawBuffers), MY(ReadBuffer), MY(InvalidateFramebuffer), MY(InvalidateSubFramebuffer), { "glDiscardFramebufferEXT", (void *)my_InvalidateFramebuffer }, MY(GetFramebufferAttachmentParameteriv),
    MY(ActiveTexture), MY(BindTexture), MY(TexParameteri), MY(TexParameteriv), MY(TexParameterf), MY(TexParameterfv), MY(GetTexParameteriv), MY(GenerateMipmap), MY(TexImage2D), MY(TexSubImage2D), MY(TexStorage2D),
    { "glTexStorage2DEXT", (void *)my_TexStorage2D }, MY(CopyTexSubImage2D), MY(FramebufferTexture2D), MY(DeleteTextures), { "glEGLImageTargetTexture2DOES", (void *)my_ImageTexture }, MY(ShaderSource), MY(CompileShader), MY(LinkProgram), MY(UseProgram),
    MY(DrawArrays), MY(DrawElements), MY(DrawRangeElements), MY(DrawArraysInstanced), MY(DrawElementsInstanced), { "glDrawArraysInstancedEXT", (void *)my_DrawArraysInstanced }, { "glDrawElementsInstancedEXT", (void *)my_DrawElementsInstanced },
    MY(GetString), MY(GetStringi), MY(GetIntegerv), { "glInsertEventMarkerEXT", (void *)none }, { "glPushGroupMarkerEXT", (void *)none }, { "glPopGroupMarkerEXT", (void *)none }, { "glLabelObjectEXT", (void *)none },
#undef MY
};
static void find_functions(void) {
    for (size_t i = 0; i < LEN(names); i++) {
        for (size_t j = 0; j < LEN(mine); j++) if (!strcmp(mine[j][0], names[i].name)) functions[i] = (void *)mine[j][1];
        if (!functions[i]) functions[i] = egl_proc(names[i].name);
        if (!functions[i] && strlen(names[i].name) > 3) {        /* glFooOES, glFooEXT: the core one */
            char n[96]; snprintf(n, sizeof n, "%s", names[i].name); size_t k = strlen(n);
            if (!strcmp(n + k - 3, "OES") || !strcmp(n + k - 3, "EXT") || !strcmp(n + k - 3, "KHR")) { n[k - 3] = 0; functions[i] = egl_proc(n); }
        }
    }
}

/* ---- showing a surface: into the window's buffer, line by line, from the top ---- */
static int64_t show_surface(surface *s, image *i) {
    context *c = cur;
    if (!c || !s || !i) return -L_EINVAL;
    GLuint fbo = surface_fbo();
    uint8_t *to = k_shm_memory(i->held);
    if (!to) return -L_EINVAL;
    int w = MIN(i->w, s->w), h = MIN(i->h, s->h_);
    GLint read, pack, row, align;
    glGetIntegerv(READ_FB_BINDING, &read), glGetIntegerv(PACK_BUFFER_BINDING, &pack), glGetIntegerv(PACK_ROW_LENGTH, &row), glGetIntegerv(PACK_ALIGNMENT, &align);
    glBindFramebuffer(READ_FB, fbo), glBindBuffer(PIXEL_PACK, 0), glPixelStorei(PACK_ROW_LENGTH, 0), glPixelStorei(PACK_ALIGNMENT, 4);
    uint8_t *all = malloc((size_t)w * (size_t)h * 4);
    uint64_t from = k_now();
    glReadPixels(0, 0, w, h, RGBA, UBYTE, all);
    for (int y = 0; y < h; y++) {
        const uint8_t *p = all + (size_t)(h - 1 - y) * (size_t)w * 4; uint8_t *o = to + (size_t)y * (size_t)i->stride;
        if (i->swapped) memcpy(o, p, (size_t)w * 4);
        else for (int x = 0; x < w; x++) o[4 * x] = p[4 * x + 2], o[4 * x + 1] = p[4 * x + 1], o[4 * x + 2] = p[4 * x], o[4 * x + 3] = p[4 * x + 3];
    }
    /* HARBOR_WINDOW_PICTURES=DIR (Linux tests): what a program drew into its window, as DIR/wNNNN-WxH.ppm, the first 3 of each size
     * and then one every 5 s (the screen picture shows only what the composer put together) */
    static const char *wdir; static int wn; static uint64_t wlast; static int wsizes[8][3];
    if (!wdir) wdir = getenv("HARBOR_WINDOW_PICTURES") ? getenv("HARBOR_WINDOW_PICTURES") : "";
    if (*wdir && w > 1 && h > 1) {
        int k = 0; while (k < 8 && wsizes[k][0] && (wsizes[k][0] != w || wsizes[k][1] != h)) k++;
        if (k < 8 && !wsizes[k][0]) wsizes[k][0] = w, wsizes[k][1] = h;
        bool want = (k < 8 && wsizes[k][2] < 3) || k_now() - wlast > 5000000000ull;
        if (want && wn < 400) {
            if (k < 8) wsizes[k][2]++;
            wlast = k_now();
            char pn[1200]; snprintf(pn, sizeof pn, "%s/w%04d-%dx%d.ppm", wdir, wn++, w, h);
            FILE *o = fopen(pn, "wb");
            if (o) { fprintf(o, "P6 %d %d 255\n", w, h); for (int y = h - 1; y >= 0; y--) for (int x = 0; x < w; x++) { const uint8_t *p = all + ((size_t)y * (size_t)w + (size_t)x) * 4; putc(p[0], o), putc(p[1], o), putc(p[2], o); } fclose(o); }
        }
    }
    free(all);
    k_drawn(from, k_now());
    glBindFramebuffer(READ_FB, (GLuint)read), glBindBuffer(PIXEL_PACK, (GLuint)pack), glPixelStorei(PACK_ROW_LENGTH, row), glPixelStorei(PACK_ALIGNMENT, align);
    static _Atomic int told;
    if (atomic_fetch_add(&told, 1) < 5) k_say("gpu: a picture of %dx%d went to a window's buffer", w, h);
    lock(&drew_l);
    int k = 0; while (k < (int)LEN(drew) && drew[k].n && strncmp(drew[k].comm, PROC->comm, 16)) k++;
    if (k < (int)LEN(drew)) { if (!drew[k].n) memcpy(drew[k].comm, PROC->comm, 16); drew[k].n++; }
    unlock(&drew_l);
    return 0;
}
void k_gpu_stuck_say(void) {             /* as gpu_apple.m; here the screen line of msh.c says it too */
    static _Atomic int told; uint64_t now = k_now();
    for (int k = 0; k < (int)LEN(inside); k++) { uint64_t since = inside[k].since; if (since && now - since > 5000000000ull && atomic_fetch_add(&told, 1) < 30) k_say("gpu: %.16s[%d] has been in call %#llx for %llu ms", inside[k].comm, inside[k].tid, (unsigned long long)inside[k].nr, (unsigned long long)((now - since) / 1000000)); }
}
/* Who drew how many pictures into windows (Linux tests: msh.c says it every 10 s) */
void k_gpu_drawn(char *out, size_t room) {
    size_t at = 0; *out = 0;
    lock(&drew_l);
    for (int k = 0; k < (int)LEN(drew) && drew[k].n && at < room; k++) at += (size_t)snprintf(out + at, room - at, " %.16s %llu", drew[k].comm, (unsigned long long)drew[k].n);
    unlock(&drew_l);
    uint64_t now = k_now();
    for (int k = 0; k < (int)LEN(inside) && at < room; k++) { uint64_t since = inside[k].since; if (since && now - since > 2000000000ull) at += (size_t)snprintf(out + at, room - at, "; %.16s[%d] in gpu call %#llx (%s) for %llu ms", inside[k].comm, inside[k].tid, (unsigned long long)inside[k].nr, inside[k].nr >= GPU_GL && inside[k].nr - GPU_GL < LEN(names) ? names[inside[k].nr - GPU_GL].name : "", (unsigned long long)((now - since) / 1000000)); }
}
static bool image_of(int fd, int w, int h, int stride, bool swapped, image *out) {
    k_file *f = k_fd(fd);
    if (!f || f->ops != &k_shm_ops) { if (f) { k_say("gpu: a buffer that the GPU cannot see: %s", f->ops->name); k_put(f); } return false; }
    *out = (image){ f, w, h, stride, swapped };
    return true;
}

/* ---- calls ---- */
void k_gpu_call(void *fn, const uint64_t *x, const void *q, const void *more, uint64_t bytes, void *sp);
typedef uint64_t (*caller)(void *, const uint64_t *, const void *, const void *, uint64_t, void *);
static int64_t other(uint64_t n, const uint64_t *a) {
    switch (n) {
    case GPU_CONTEXT: {
        context *from = a[0] ? thing(a[0], K_CONTEXT) : NULL, *c = calloc(1, sizeof *c);
        const int attrs[] = { 0x3098, 3, 0x3038 };
        c->gl = eglCreateContext_(display, config, from ? from->gl : NULL, attrs);
        if (!c->gl) { free(c); k_say("gpu: no context"); return -L_ENOMEM; }
        c->h.kind = K_CONTEXT, c->h.owner = PROC->pid;
        if (from) c->g = from->g, c->g->refs++; else { c->g = calloc(1, sizeof *c->g); c->g->refs = 1; pthread_mutex_init(&c->g->m, NULL); }
        return keep(c);
    }
    case GPU_CONTEXT_END: { context *c = thing(a[0], K_CONTEXT); if (c && c != cur) { drop_thing(a[0]); eglDestroyContext_(display, c->gl); } return 0; }
    case GPU_IMAGE_END: { imagething *i = drop_thing(a[0]); if (i) { if (i->i.held) k_put(i->i.held); } return 0; }      /* the struct stays: textures may still name it */
    case GPU_SURFACE: { surface *s = calloc(1, sizeof *s); s->h.kind = K_SURFACE, s->h.owner = PROC->pid, s->w = (int)a[0], s->h_ = (int)a[1], s->bits = (int)a[2]; return keep(s); }
    case GPU_SURFACE_END: { surface *s = thing(a[0], K_SURFACE); if (s && s != cur_s) drop_thing(a[0]); return 0; }
    case GPU_CURRENT: {
        context *c = a[0] ? thing(a[0], K_CONTEXT) : NULL; surface *s = a[1] ? thing(a[1], K_SURFACE) : NULL;
        if ((a[0] && !c) || (a[1] && !s)) return -L_EINVAL;
        surface *old = cur_s; bool was = false, was_read = false;
        if (c && c == cur) { GLint f; glGetIntegerv(DRAW_FB_BINDING, &f); was = !f || (old && (GLuint)f == old->fbo); glGetIntegerv(READ_FB_BINDING, &f); was_read = !f || (old && (GLuint)f == old->fbo); }
        else if (cur) glFlush();
        if (!eglMakeCurrent_(display, NULL, NULL, c ? c->gl : NULL)) return -L_EINVAL;
        bool first = c != cur;
        cur = c, cur_s = s, k_self()->pinned = c != NULL;
        if (c && s) {
            GLuint f = surface_fbo();
            if (first) { GLint v[4]; glGetIntegerv(0x0BA2, v); if (!v[2] && !v[3]) glViewport(0, 0, s->w, s->h_); was = was_read = true; }
            if (was) glBindFramebuffer(DRAW_FB, f);
            if (was_read) glBindFramebuffer(READ_FB, f);
        }
        return 0;
    }
    case GPU_SHOW: { image i; if (!image_of((int)a[1], (int)a[2], (int)a[3], (int)a[4], a[5], &i)) return -L_EINVAL; int64_t r = show_surface(thing(a[0], K_SURFACE), &i); k_put(i.held); return r; }
    case GPU_IMAGE: { imagething *x = calloc(1, sizeof *x); x->h.kind = K_IMAGE; if (!image_of((int)a[0], (int)a[1], (int)a[2], (int)a[3], a[4], &x->i)) { free(x); return -L_EINVAL; } if (a[5] >= 24 && a[5] <= 27) x->i.video = (int)a[5]; return keep(x); }
    case GPU_FENCE: if (cur) glFlush(); return -1;
    }
    return -L_ENOSYS;
}
static uint64_t gpu(k_thread *t, uint64_t nr) {
    if (nr >= GPU_CONTEXT) return (uint64_t)other(nr, t->r.x);
    size_t i = nr - GPU_GL;
    if (i >= LEN(names)) return (uint64_t)-L_ENOSYS;
    if (!functions[i]) { k_missing(names[i].name, 0, 0); return 0; }
    if (!cur) return 0;
    /* Linux: every argument on the stack has 8 bytes, here as there */
    size_t n = strlen(names[i].stack);
    return ((caller)k_gpu_call)(functions[i], t->r.x, t->r.q, (const void *)(t->r.sp + 16), n * 8, NULL);
}
static __thread char *stack;
int64_t k_gpu(k_thread *t, uint64_t nr) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    if (!host()) return nr == GPU_FENCE ? -1 : -L_ENOSYS;
    pthread_once(&once, find_functions);
    enum { SIZE = 4 << 20 };                /* Mesa needs more than a thread of a program has */
    if (!stack) stack = malloc(SIZE);
    const uint64_t x[8] = { (uint64_t)t, nr };
    /* Linux tests: which calls take long or never come back (msh.c says it every 10 s with k_gpu_drawn) */
    int slot = -1; for (int k = 0; k < (int)LEN(inside) && slot < 0; k++) { uint64_t z = 0; if (atomic_compare_exchange_strong(&inside[k].since, &z, k_now())) slot = k; }
    if (slot >= 0) inside[slot].nr = nr, inside[slot].tid = t->tid, memcpy(inside[slot].comm, PROC->comm, 16);
    int64_t r = (int64_t)((caller)k_gpu_call)((void *)gpu, x, NULL, NULL, 0, stack + SIZE);
    if (slot >= 0) {
        uint64_t took = k_now() - inside[slot].since; atomic_store(&inside[slot].since, 0);
        static _Atomic int told; if (took > 1000000000ull && atomic_fetch_add(&told, 1) < 40) k_say("gpu: call %#llx (%s) of %.16s[%d] took %llu ms", (unsigned long long)nr, nr >= GPU_GL && nr - GPU_GL < LEN(names) ? names[nr - GPU_GL].name : "", PROC->comm, t->tid, (unsigned long long)(took / 1000000));
    }
    return r;
}
void k_gpu_thread_gone(void) { if (cur) { glFlush(); eglMakeCurrent_(display, NULL, NULL, NULL); cur = NULL, cur_s = NULL; } }
void k_gpu_gone(int pid) {
    pthread_mutex_lock(&things_m);
    for (int i = 1; i < MAXT; i++) { thing_head *x = things[i]; if (x && x->kind == K_SURFACE && x->owner == pid) things[i] = NULL; }
    pthread_mutex_unlock(&things_m);
}
#endif
