/* HarmonyOS 7's screen. render_service loads the display composer and the allocator of Droidmony (drivers/display, here in drivers/), and those
 * talk over one socket, /dev/unix/socket/mshdisp, in the packets of Droidmony's protocol/disp.h. On Android an app answers them; here the kernel
 * does (pipe.c hands a connection to that name to this file):
 *
 *   D_DISPLAY   the screen's size, refresh and density (D_HELLO)
 *   D_ALLOC     memory for a picture that may be shown: an IOSurface on iOS, so the app shows the very memory HarmonyOS drew into
 *   D_PLAIN     memory for anything else
 *   D_SHOW      a frame: its layers by the inode of their memory. One layer goes to the screen as it is; several are put together here
 *   D_DONE      back: the frame is on the screen, and its fence (ioctl MSH_FENCE on the socket) is over
 *   D_VSYNC     back: a beat for every refresh, 30 a second while the system boots
 *
 * Droidmony: upstream/droidmony/protocol/disp.h, native/screen.cc (AGPL-3.0). */
#include "kernel.h"
#include <stdio.h>

enum { D_ALLOC = 1, D_FREE, D_DISPLAY, D_SHOW, D_HELLO, D_VSYNC, D_DONE, D_AUDIO, D_VIDEO, D_POWER, D_CAMERA, D_MIC, D_PLAIN, D_VIBRATOR, D_LIGHT, D_SENSOR };
enum { D_MAXL = 12, META = 16384 };
typedef struct { uint64_t ino; int32_t dst[4], crop[4]; float alpha; uint32_t fmt, flags, color; int32_t fence; float over; } dlayer;
typedef struct { uint32_t type, n; uint64_t seq; int32_t w, h, hz, dpi; uint32_t fmt, stride; uint64_t usage, size; dlayer l[D_MAXL]; } dmsg;
#define HEAD offsetof(dmsg, l)
_Static_assert(sizeof(dlayer) == 64, "DLayer"); _Static_assert(offsetof(dmsg, l) == 56, "DMsg");
#define MSH_FENCE 0xC0084D01                 /* _IOWR('M', 1, u64): a fence that is over once frame SEQ (the u64) is on the screen; the fd comes back in it */

static k_lock l = K_LOCK_INIT;

/* ---- who is connected ---- */
typedef struct conn { void *sock; _Atomic int refs; _Atomic uint64_t done; k_queue q; bool display, gone; struct conn *next; } conn;
static conn *conns;
static conn *find(void *sock) { for (conn *c = conns; c; c = c->next) if (c->sock == sock) return c; return NULL; }
static void conn_put(conn *c) { if (atomic_fetch_sub(&c->refs, 1) == 1) free(c); }
bool k_msh_named(const char *path) { return !strcmp(path, "/dev/unix/socket/mshdisp"); }
void k_msh_open(void *sock) {
    conn *c = calloc(1, sizeof *c);
    c->sock = sock, c->refs = 1; k_queue_init(&c->q);
    lock(&l); c->next = conns, conns = c; unlock(&l);
}
void k_msh_gone(void *sock) {
    lock(&l);
    conn *c = NULL;
    for (conn **p = &conns; *p; p = &(*p)->next) if ((*p)->sock == sock) { c = *p; *p = c->next; break; }
    unlock(&l);
    if (!c) return;
    c->gone = true, c->done = ~0ull;       /* nobody waits for its frames any more */
    k_wake(&c->q);
    k_sock_unserve(sock);
    k_msh_sound_gone(sock);
    conn_put(c);
}
static void answer(void *sock, dmsg *m, size_t n, k_file *file) { if (k_sock_answer(sock, m, n, file) == -L_EPIPE) { } }

/* ---- fences: sync files that are over when the composer's frame of that number is on the screen ---- */
typedef struct { conn *c; uint64_t seq; } fence;
static int fence_poll(k_file *f, k_poll *w) { fence *x = f->p; if (w) w->add(w, &x->c->q); return x->c->done >= x->seq ? P_IN : 0; }
static int64_t fence_open(conn *c, uint64_t seq);
static int64_t fence_ioctl(k_file *f, uint64_t cmd, uint64_t arg) {
    fence *x = f->p;
    switch (cmd & 0xFFFF) {
    case 0x3E03: {                          /* SYNC_IOC_MERGE: the later of the two */
        int32_t other; memcpy(&other, (char *)arg, 4);
        k_file *g = k_fd(other); uint64_t seq = x->seq;
        if (g && g->ops == f->ops && ((fence *)g->p)->c == x->c) seq = MAX(seq, ((fence *)g->p)->seq);
        if (g) k_put(g);
        int64_t fd = fence_open(x->c, seq);
        if (fd < 0) return fd;
        *(int32_t *)(arg + 36) = (int32_t)fd;
        return 0;
    }
    case 0x3E04: {                          /* SYNC_IOC_FILE_INFO: named msh-SEQ, which the composer looks for before it closes one */
        uint8_t *p = (uint8_t *)arg; uint32_t room; uint64_t to; int32_t status = x->c->done >= x->seq;
        memcpy(&room, p + 40, 4), memcpy(&to, p + 48, 8);
        memset(p, 0, 32), snprintf((char *)p, 32, "msh-%llu", (unsigned long long)x->seq);
        memcpy(p + 32, &status, 4); uint32_t one = 1; memcpy(p + 40, &one, 4);
        if (room && to) {
            struct { char object[32], driver[32]; int32_t status; uint32_t flags; uint64_t when; } i = { "screen", "msh", status, 0, k_now() };
            if (!k_copy((void *)to, &i, sizeof i)) return -L_EFAULT;
        }
        return 0;
    }
    }
    return -L_ENOTTY;
}
static void fence_stat(k_file *f, struct l_stat *s) { s->mode = 0100600, s->dev = 13, s->ino = (uint64_t)f->p >> 4; }
static void fence_close(k_file *f) { fence *x = f->p; conn_put(x->c); free(x); }
static const k_ops fence_ops = { .name = "sync_file", .poll = fence_poll, .ioctl = fence_ioctl, .stat = fence_stat, .close = fence_close };
static int64_t fence_open(conn *c, uint64_t seq) {
    fence *x = malloc(sizeof *x);
    x->c = c, x->seq = seq; atomic_fetch_add(&c->refs, 1);
    return k_fd_new(k_file_new(&fence_ops, x, 2), true, 0);
}
int64_t k_msh_ioctl(void *sock, uint64_t cmd, uint64_t arg) {
    if (cmd != MSH_FENCE) return -L_ENOTTY;
    lock(&l); conn *c = find(sock); if (c) atomic_fetch_add(&c->refs, 1); unlock(&l);
    if (!c) return -L_EPIPE;
    uint64_t seq; int64_t r;
    if (!k_copy(&seq, (void *)arg, 8)) r = -L_EFAULT;
    else if (c->done >= seq) r = -L_EALREADY;           /* nothing to wait for: the composer gives -1 */
    else if ((r = fence_open(c, seq)) >= 0) { uint64_t v = (uint64_t)r; if (!k_copy((void *)arg, &v, 8)) r = -L_EFAULT; else r = 0; }
    conn_put(c);
    return r;
}
static void done(conn *c, uint64_t seq) { if (seq > c->done) c->done = seq; k_wake(&c->q); }

/* ---- memory for pictures, by the inode programs see (mem.c's shm_stat) ---- */
typedef struct { k_file *m; uint32_t w, h, stride, fmt; } buffer;
static buffer bufs[8192];
static uint64_t ino_of(k_file *f) { return (uint64_t)f->p >> 4; }
static buffer *buf_find(uint64_t ino) { for (size_t i = 0; i < LEN(bufs); i++) if (bufs[i].m && ino_of(bufs[i].m) == ino) return &bufs[i]; return NULL; }
static void buf_add(k_file *m, uint32_t w, uint32_t h, uint32_t stride, uint32_t fmt) {
    lock(&l);
    for (size_t i = 0; i < LEN(bufs); i++) if (!bufs[i].m) { bufs[i] = (buffer){ k_hold(m), w, h, stride, fmt }; break; }
    unlock(&l);
}
static void buf_drop(uint64_t ino) {
    lock(&l); buffer *b = buf_find(ino); k_file *m = b ? b->m : NULL; if (b) b->m = NULL; unlock(&l);
    if (m) k_put(m);
}
/* HarmonyOS' numbers of the formats with four bytes a point (graphic_common's PixelFormat) and DRM's names, which the screen takes */
static uint32_t drm(uint32_t f) { return f == 12 ? 0x34324241 : f == 11 ? 0x34324258 : f == 20 ? 0x34325241 : f == 19 ? 0x34325258 : 0; }      /* AB24 XB24 AR24 XR24 */

/* ---- frames ---- */
static k_file *mixed[2]; static int mixed_at;          /* where several layers are put together, one after the other */
static int sw, sh, shz;
static uint32_t at(const uint8_t *p, uint32_t fmt) { uint32_t v; memcpy(&v, p, 4); if (fmt == 12 || fmt == 11) v = (v & 0xFF00FF00) | (v >> 16 & 0xFF) | (v & 0xFF) << 16; if (fmt == 11 || fmt == 19) v |= 0xFF000000; return v; }      /* as BGRA */
static void mix(uint32_t *out, int ow, int oh, size_t ostride, const dlayer *d, const buffer *b) {
    int x0 = MAX(d->dst[0], 0), y0 = MAX(d->dst[1], 0), x1 = MIN(d->dst[0] + d->dst[2], ow), y1 = MIN(d->dst[1] + d->dst[3], oh);
    const uint8_t *src = b ? k_shm_memory(b->m) : NULL;
    uint32_t a = (uint32_t)(d->alpha * 255 + .5f), opaque = d->flags & 2;
    int cw = d->crop[2] > 0 ? d->crop[2] : b ? (int)b->w : 1, ch = d->crop[3] > 0 ? d->crop[3] : b ? (int)b->h : 1;
    for (int y = y0; y < y1; y++) {
        uint32_t *o = (uint32_t *)((uint8_t *)out + (size_t)y * ostride);
        int sy = b ? d->crop[1] + (int)((int64_t)(y - d->dst[1]) * ch / MAX(d->dst[3], 1)) : 0;
        if (b && (sy < 0 || sy >= (int)b->h)) continue;
        for (int x = x0; x < x1; x++) {
            uint32_t c;
            if (!b) c = 0xFF000000 | (d->color & 0xFF) << 16 | (d->color & 0xFF00) | (d->color >> 16 & 0xFF);
            else { int sx = d->crop[0] + (int)((int64_t)(x - d->dst[0]) * cw / MAX(d->dst[2], 1)); if (sx < 0 || sx >= (int)b->w) continue; c = at(src + (size_t)sy * b->stride + (size_t)sx * 4, b->fmt); }
            uint32_t ca = opaque ? 255 : c >> 24, k = ca * a / 255;
            if (k == 255) { o[x] = c | 0xFF000000; continue; }
            uint32_t was = o[x], r = 0xFF000000;
            for (int s = 0; s < 24; s += 8) r |= (((c >> s & 255) * a / 255 + (was >> s & 255) * (255 - k) / 255) > 255 ? 255 : ((c >> s & 255) * a / 255 + (was >> s & 255) * (255 - k) / 255)) << s;
            o[x] = r;
        }
    }
}
static _Atomic uint64_t frames_shown;
static void show(conn *c, const dmsg *m) {
    atomic_fetch_add(&frames_shown, 1);
    const dlayer *one = m->n == 1 && !(m->l[0].flags & 1) ? &m->l[0] : NULL;
    lock(&l);
    buffer b1 = { 0 }; buffer *found = one ? buf_find(one->ino) : NULL;
    if (found) b1 = *found, k_hold(b1.m);
    unlock(&l);
    static _Atomic int told;
    if (found && drm(b1.fmt)) {             /* the whole screen in one picture: shown as it is */
        int w = one->crop[2] > 0 && one->crop[2] < (int)b1.w ? one->crop[2] : (int)b1.w, h = one->crop[3] > 0 && one->crop[3] < (int)b1.h ? one->crop[3] : (int)b1.h;
        k_screen_show(b1.m, (uint32_t)w, (uint32_t)h, b1.stride, drm(b1.fmt));
        if (atomic_fetch_add(&told, 1) < 3) k_say("msh: frame %llu, %dx%d of format %u, shown as it is", (unsigned long long)m->seq, w, h, b1.fmt);
    } else {
        k_file *o = mixed[mixed_at ^= 1];
        if (!o) o = mixed[mixed_at] = k_shm_picture("msh-screen", sw, sh, sw * 4);
        uint32_t *out = k_shm_memory(o);
        memset(out, 0, (size_t)sw * sh * 4);
        for (uint32_t i = 0; i < m->n && i < D_MAXL; i++) {
            const dlayer *d = &m->l[i];
            if (d->flags & 1) { mix(out, sw, sh, (size_t)sw * 4, d, NULL); continue; }
            lock(&l); buffer b = { 0 }, *x = buf_find(d->ino); if (x) b = *x, k_hold(b.m); unlock(&l);
            if (!x) continue;
            if (drm(b.fmt) && !(d->flags >> 2 & 3)) mix(out, sw, sh, (size_t)sw * 4, d, &b);
            else if (atomic_fetch_add(&told, 1) < 20) k_say("msh: a layer of format %u, turned %u, is left out", b.fmt, d->flags >> 2 & 3);
            k_put(b.m);
        }
        k_screen_show(o, (uint32_t)sw, (uint32_t)sh, (uint32_t)sw * 4, 0x34325258);
        if (atomic_fetch_add(&told, 1) < 3) k_say("msh: frame %llu, %u layers put together", (unsigned long long)m->seq, m->n);
    }
    if (found) k_put(b1.m);
    done(c, m->seq);
    dmsg r; memset(&r, 0, HEAD); r.type = D_DONE, r.seq = m->seq;
    answer(c->sock, &r, HEAD, NULL);
}

/* ---- the beat: 30 a second while HarmonyOS boots (its first minute of pictures), then the screen's own ---- */
static k_timer beat; static uint64_t first_display;
static void tick(void *arg) {
    uint64_t now = k_now();
    void *socks[64]; int n = 0;
    lock(&l);
    for (conn *c = conns; c && n < 64; c = c->next) if (c->display) socks[n++] = c->sock, atomic_fetch_add(&c->refs, 1);
    unlock(&l);
    dmsg m; memset(&m, 0, HEAD); m.type = D_VSYNC, m.seq = now;
    for (int i = 0; i < n; i++) answer(socks[i], &m, HEAD, NULL);
    lock(&l);
    for (int i = 0; i < n; i++) for (conn *c = conns; c; c = c->next) if (c->sock == socks[i]) { conn_put(c); break; }
    unlock(&l);
    /* references of connections that ended meanwhile are not given back: a few bytes */
    static uint64_t stuck_said; void k_gpu_stuck_say(void);
    if (now - stuck_said > 10000000000ull) { stuck_said = now; k_gpu_stuck_say(); }
#ifdef __linux__
    static uint64_t said;                   /* Linux tests: how the screen goes, every 10 s */
    if (now - said > 10000000000ull) { said = now; void k_gpu_drawn(char *, size_t); char d[600]; k_gpu_drawn(d, sizeof d); int maps = 0; FILE *mf = fopen("/proc/self/maps", "r"); if (mf) { int ch; while ((ch = getc(mf)) != EOF) maps += ch == 10; fclose(mf); } void harbor_code_places(char *, size_t); char cp[600]; harbor_code_places(cp, 300); { void harbor_great_places(char *, size_t); size_t k = strlen(cp); cp[k++] = 59, cp[k++] = 32; harbor_great_places(cp + k, sizeof cp - k); } uint64_t mm[4]; void harbor_memory(uint64_t[4]); harbor_memory(mm); void k_kept_debug(void); k_kept_debug(); void harbor_storage(char *, size_t); char st[600]; harbor_storage(st, sizeof st); k_say("%s", st); k_say("screen: %llu frames shown; host mappings %d; programs %llu MB (code %llu, closed %llu); %s; pictures drawn into windows:%s", (unsigned long long)frames_shown, maps, (unsigned long long)mm[0] >> 20, (unsigned long long)mm[1] >> 20, (unsigned long long)mm[2] >> 20, cp, d); }
#endif
    bool booting = now - first_display < 60000000000ull;
    k_timer_set(&beat, now + 1000000000ull / (uint64_t)(booting ? 30 : MAX(shz, 1)));
}

void k_msh_got(void *sock, const void *data, size_t n, k_file **files, int nfile) {
    dmsg m; memset(&m, 0, sizeof m);
    if (n < HEAD) return;
    memcpy(&m, data, MIN(n, sizeof m));
    lock(&l); conn *c = find(sock); if (c) atomic_fetch_add(&c->refs, 1); unlock(&l);
    if (!c) return;
    switch (m.type) {
    case D_DISPLAY: {
        k_screen_size(&sw, &sh, &shz);
        dmsg r; memset(&r, 0, HEAD);
        r.type = D_HELLO, r.w = sw, r.h = sh, r.hz = shz, r.dpi = getenv("HARBOR_DPI") ? atoi(getenv("HARBOR_DPI")) : 480;      /* HarmonyOS' density (app/main.m sets it; the same in DMS' config) */
        lock(&l); bool first = !first_display; if (first) first_display = k_now(); c->display = true; unlock(&l);
        if (first) { beat.fn = tick; k_timer_set(&beat, k_now() + 33000000); }
        k_say("msh: the display driver is here: screen for HarmonyOS %dx%d at %d Hz, %d dpi", sw, sh, shz, r.dpi);
        answer(sock, &r, HEAD, NULL);
        break;
    }
    case D_ALLOC: case D_PLAIN: {
        k_file *f = NULL;
        uint64_t size = (m.size + META - 1) / META * META + META;         /* the picture, then a table of what goes with it (drivers/display/gralloc.cc) */
        if (m.type == D_ALLOC && drm(m.fmt) && m.w > 0 && m.h > 0 && m.stride >= (uint32_t)m.w * 4 && size < (1ull << 31)) {
            f = k_shm_picture_room("msh-picture", m.w, m.h, (int)m.stride, size);
            if (f) buf_add(f, (uint32_t)m.w, (uint32_t)m.h, m.stride, m.fmt);
        } else if (size < (1ull << 31)) f = k_shm_new(m.type == D_ALLOC ? "msh-picture" : "msh-plain", size);
        static _Atomic int told;
        if (atomic_fetch_add(&told, 1) < 8) k_say("msh: memory for %dx%d of format %u, %llu bytes%s", m.w, m.h, m.fmt, (unsigned long long)m.size, f && k_shm_surface(f) ? ", an IOSurface" : "");
        dmsg r; memset(&r, 0, HEAD); r.type = m.type, r.size = f ? f->size : 0;
        answer(sock, &r, HEAD, f);
        break;
    }
    case D_FREE: buf_drop(m.seq); break;
    case D_SHOW: show(c, &m); break;
    case D_AUDIO: case D_MIC: {             /* sound (kernel/sound.c): w Hz, h channels, fmt 1 s16, 2 float, 3 s24, 4 s32; stride bytes per frame, n frames per write */
        uint64_t size; k_file *f = k_msh_sound_open(sock, m.type == D_MIC, m.w, m.h, (int)m.fmt, (int)m.stride, (int)m.n, &size);
        dmsg r; memset(&r, 0, HEAD); r.type = m.type, r.size = size;
        answer(sock, &r, HEAD, f);         /* the answer takes the file's reference; the ring keeps its own */
        break;
    }
    case D_LIGHT: break;
    case D_POWER: break;
    default: { static _Atomic int told; if (atomic_fetch_add(&told, 1) < 10) k_say("msh: packet %u is not answered here", m.type); }
    }
    conn_put(c);
    (void)files, (void)nfile;              /* the fences of frames: Harbor's GPU has finished before a picture is handed on */
}
