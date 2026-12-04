/* The game dlopen()s libvorbisfile and libmpg123 at startup and resolves their functions with dlsym().
   Those calls are served here: dlopen/dlsym hand out synthetic guest addresses for shims that marshal
   32-bit guest arguments onto the host libraries (loaded at runtime, so there is no link-time dependency).
   Install the host libraries with:  brew install libvorbis mpg123   (macOS)   or   apt install libvorbisfile3 libmpg123-0 */
#define _GNU_SOURCE
#include "rt.h"
#include <stdlib.h>
#include <dlfcn.h>
#define S(name) void shim##name(CPU *c)
#define A(n) ARG32(c,n)
static int atr = -1;
#define ATR(...) do { if (atr < 0) atr = getenv("TIG_TRACE_AUDIO") != 0; if (atr) fprintf(stderr, __VA_ARGS__); } while (0)

/* ---------------- locating the host libraries ---------------- */
static void *try_open(const char *const *names){
    const char *dir = getenv("TIG_LIB_DIR"); char buf[1024];
    if (dir) for (; *names; names++) { snprintf(buf, sizeof buf, "%s/%s", dir, *names); void *h = dlopen(buf, RTLD_NOW); if (h) return h; }
    return 0;
}
static void *open_host(const char *const *names){
    void *h = try_open(names); if (h) return h;
    static const char *const prefixes[] = { "", "/opt/homebrew/lib/", "/usr/local/lib/", "/usr/lib/x86_64-linux-gnu/", "/usr/lib/aarch64-linux-gnu/", 0 };
    for (const char *const *p = prefixes; *p; p++) for (const char *const *n = names; *n; n++) {
        char buf[1024]; snprintf(buf, sizeof buf, "%s%s", *p, *n); h = dlopen(buf, RTLD_NOW); if (h) return h;
    }
    return 0;
}

/* ---------------- libvorbisfile (host declarations: the few types we need) ---------------- */
typedef struct { int version, channels; long rate, bitrate_upper, bitrate_nominal, bitrate_lower, bitrate_window; void *codec_setup; } HVorbisInfo;
typedef struct { size_t (*read)(void*,size_t,size_t,void*); int (*seek)(void*,int64_t,int); int (*close)(void*); long (*tell)(void*); } HOvCallbacks;
static struct {
    void *h;
    int  (*open_callbacks)(void*, void*, const char*, long, HOvCallbacks);
    HVorbisInfo *(*info)(void*, int);
    int64_t (*pcm_total)(void*, int);
    int  (*pcm_seek)(void*, int64_t);
    long (*read)(void*, char*, int, int, int, int, int*);
    int  (*clear)(void*);
} vf;
typedef struct { uint8_t *data; size_t len, pos; void *host_vf; uint32_t g_info, g_close, g_ds; } Stream;
static size_t m_read(void *p, size_t sz, size_t n, void *ds){ Stream *s = ds; size_t want = sz * n; if (s->pos + want > s->len) want = s->len - s->pos; memcpy(p, s->data + s->pos, want); s->pos += want; return sz ? want / sz : 0; }
static int    m_seek(void *ds, int64_t off, int wh){ Stream *s = ds; int64_t np = wh == 0 ? off : wh == 1 ? (int64_t)s->pos + off : (int64_t)s->len + off; if (np < 0 || np > (int64_t)s->len) return -1; s->pos = (size_t)np; return 0; }
static int    m_close(void *ds){ (void)ds; return 0; }
static long   m_tell(void *ds){ return (long)((Stream *)ds)->pos; }

S(_ov_open_callbacks){          /* (datasource, OggVorbis_File*, initial, ibytes, ov_callbacks BY VALUE: read,seek,close,tell) */
    uint32_t ds = A(0), gvf = A(1), initial = A(2), ibytes = A(3);
    uint32_t rd = A(4), cl = A(6);
    Stream *s = calloc(1, sizeof *s); size_t cap = 1 << 20;
    s->data = malloc(cap); if (ibytes && initial) { memcpy(s->data, G + initial, ibytes); s->len = ibytes; }
    uint32_t tmp = gmalloc(65536);                                        /* slurp the guest stream through its own read callback */
    for (;;) {
        uint32_t a[4] = { tmp, 1, 65536, ds }; uint32_t n = guest_invoke(c, rd, 4, a);
        if (!n || n > 65536) break;
        if (s->len + n > cap) { while (s->len + n > cap) cap *= 2; s->data = realloc(s->data, cap); }
        memcpy(s->data + s->len, G + tmp, n); s->len += n;
    }
    gfree(tmp);
    s->g_close = cl; s->g_ds = ds; s->host_vf = calloc(1, 4096);
    HOvCallbacks mcb = { m_read, m_seek, m_close, m_tell };
    int r = vf.open_callbacks(s, s->host_vf, 0, 0, mcb);
    if (r) { free(s->data); free(s->host_vf); free(s); RET32(c, (uint32_t)r); return; }
    s->g_info = gmalloc(32); st32(gvf, rt_htok(s)); ATR("[ov] open vf=0x%x ds=0x%x bytes=%zu -> stream %p\n", gvf, ds, s->len, (void*)s); RET32(c, 0);
}
static Stream *stream_of(uint32_t gvf){ return rt_hptr(ld32(gvf)); }
S(_ov_info){
    Stream *s = stream_of(A(0)); if (!s) { RET32(c, 0); return; }
    HVorbisInfo *hi = vf.info(s->host_vf, (int)A(1)); if (!hi) { RET32(c, 0); return; }
    uint32_t g = s->g_info; st32(g, hi->version); st32(g+4, hi->channels); st32(g+8, (uint32_t)hi->rate);
    st32(g+12, (uint32_t)hi->bitrate_upper); st32(g+16, (uint32_t)hi->bitrate_nominal); st32(g+20, (uint32_t)hi->bitrate_lower);
    st32(g+24, (uint32_t)hi->bitrate_window); st32(g+28, 0); RET32(c, g);
}
S(_ov_pcm_total){ Stream *s = stream_of(A(0)); int64_t r = s ? vf.pcm_total(s->host_vf, (int)A(1)) : -1; c->r[0] = (uint32_t)r; c->r[2] = (uint32_t)((uint64_t)r >> 32); }
S(_ov_pcm_seek){ Stream *s = stream_of(A(0)); ATR("[ov] pcm_seek vf=0x%x pos=%u stream=%p\n", A(0), A(1), (void*)s); int64_t pos = (int64_t)(((uint64_t)A(2) << 32) | A(1)); RET32(c, s ? (uint32_t)vf.pcm_seek(s->host_vf, pos) : (uint32_t)-1); }
S(_ov_read){                    /* (vf, buffer, length, bigendianp, word, sgned, int *bitstream) */
    Stream *s = stream_of(A(0)); if (!s) { ATR("[ov] read on dead vf=0x%x\n", A(0)); RET32(c, (uint32_t)-1); return; }
    long r = vf.read(s->host_vf, GPTR(A(1)), (int)A(2), (int)A(3), (int)A(4), (int)A(5), A(6) ? (int *)GPTR(A(6)) : 0);
    { static unsigned nr; if ((nr++ & 255) == 0 || r <= 0) ATR("[ov] read vf=0x%x len=%u -> %ld (n=%u)\n", A(0), A(2), r, nr); }
    RET32(c, (uint32_t)(int32_t)r);
}
S(_ov_clear){
    Stream *s = stream_of(A(0)); ATR("[ov] clear vf=0x%x stream=%p\n", A(0), (void*)s); if (!s) { RET32(c, 0); return; }
    vf.clear(s->host_vf); if (s->g_close) { uint32_t a[1] = { s->g_ds }; guest_invoke(c, s->g_close, 1, a); }
    gfree(s->g_info); free(s->host_vf); free(s->data); st32(A(0), 0); RET32(c, 0);
}

/* ---------------- libmpg123 ---------------- */
static struct {
    void *h;
    int   (*init)(void); void (*exit_)(void);
    void *(*new_)(const char*, int*); void (*del)(void*);
    int   (*format_none)(void*); int (*format)(void*, long, int, int);
    int   (*open_feed)(void*); int (*feed)(void*, const unsigned char*, size_t);
    int   (*decode)(void*, const unsigned char*, size_t, unsigned char*, size_t, size_t*);
    int   (*read)(void*, unsigned char*, size_t, size_t*);
    int   (*getformat)(void*, long*, int*, int*);
} mp;
S(_mpg123_init){ RET32(c, mp.init()); }
S(_mpg123_exit){ mp.exit_(); }
S(_mpg123_new){ int e = 0; void *h = mp.new_(A(0) ? GPTR(A(0)) : 0, &e); if (A(1)) st32(A(1), (uint32_t)e); RET32(c, rt_htok(h)); }
S(_mpg123_delete){ mp.del(rt_hptr(A(0))); }
S(_mpg123_format_none){ RET32(c, mp.format_none(rt_hptr(A(0)))); }
S(_mpg123_format){ RET32(c, mp.format(rt_hptr(A(0)), (long)(int32_t)A(1), (int)A(2), (int)A(3))); }
S(_mpg123_open_feed){ RET32(c, mp.open_feed(rt_hptr(A(0)))); }
S(_mpg123_feed){ RET32(c, mp.feed(rt_hptr(A(0)), (const unsigned char *)GPTR(A(1)), A(2))); }
S(_mpg123_decode){
    size_t done = 0; int r = mp.decode(rt_hptr(A(0)), A(1) ? (const unsigned char *)GPTR(A(1)) : 0, A(2), A(3) ? (unsigned char *)GPTR(A(3)) : 0, A(4), &done);
    if (A(5)) st32(A(5), (uint32_t)done); RET32(c, (uint32_t)r);
}
S(_mpg123_read){ size_t done = 0; int r = mp.read(rt_hptr(A(0)), (unsigned char *)GPTR(A(1)), A(2), &done); if (A(3)) st32(A(3), (uint32_t)done); RET32(c, (uint32_t)r); }
S(_mpg123_getformat){
    long rate = 0; int ch = 0, enc = 0; int r = mp.getformat(rt_hptr(A(0)), &rate, &ch, &enc);
    if (A(1)) st32(A(1), (uint32_t)rate); if (A(2)) st32(A(2), (uint32_t)ch); if (A(3)) st32(A(3), (uint32_t)enc); RET32(c, (uint32_t)r);
}

/* ---------------- dlopen / dlsym / dlclose / dlerror ---------------- */
#define TOK_VORBIS 0xC0DE0100u
#define TOK_MPG    0xC0DE0101u
static const char *dl_err;
#define LOAD(lib, fld, name) do { *(void **)&lib.fld = dlsym(lib.h, name); if (!lib.fld) { dl_err = "missing symbol " name; return 0; } } while (0)
static int load_vorbis(void){
    if (vf.h) return 1;
    static const char *const n[] = { "libvorbisfile.3.dylib", "libvorbisfile.so.3", 0 };
    vf.h = open_host(n); if (!vf.h) { dl_err = "libvorbisfile not found (brew install libvorbis)"; return 0; }
    LOAD(vf, open_callbacks, "ov_open_callbacks"); LOAD(vf, info, "ov_info"); LOAD(vf, pcm_total, "ov_pcm_total");
    LOAD(vf, pcm_seek, "ov_pcm_seek"); LOAD(vf, read, "ov_read"); LOAD(vf, clear, "ov_clear"); return 1;
}
static int load_mpg(void){
    if (mp.h) return 1;
    static const char *const n[] = { "libmpg123.0.dylib", "libmpg123.so.0", 0 };
    mp.h = open_host(n); if (!mp.h) { dl_err = "libmpg123 not found (brew install mpg123)"; return 0; }
    LOAD(mp, init, "mpg123_init"); LOAD(mp, exit_, "mpg123_exit"); LOAD(mp, new_, "mpg123_new"); LOAD(mp, del, "mpg123_delete");
    LOAD(mp, format_none, "mpg123_format_none"); LOAD(mp, format, "mpg123_format"); LOAD(mp, open_feed, "mpg123_open_feed");
    LOAD(mp, feed, "mpg123_feed"); LOAD(mp, decode, "mpg123_decode"); LOAD(mp, read, "mpg123_read"); LOAD(mp, getformat, "mpg123_getformat"); return 1;
}
S(_dlopen){
    const char *p = A(0) ? GPTR(A(0)) : "";
    if (strstr(p, "libvorbisfile")) { RET32(c, load_vorbis() ? TOK_VORBIS : 0); return; }
    if (strstr(p, "libmpg123"))     { RET32(c, load_mpg() ? TOK_MPG : 0); return; }
    dl_err = "dynamic loading is only supported for the bundled audio decoders"; RET32(c, 0);
}
#define SYM(lib, name) if (!strcmp(n, #name)) { RET32(c, rt_synth(#name, shim_##name)); return; }
S(_dlsym){
    const char *n = GPTR(A(1)); uint32_t h = A(0);
    if (h == TOK_VORBIS) { SYM(vf, ov_open_callbacks) SYM(vf, ov_info) SYM(vf, ov_pcm_total) SYM(vf, ov_pcm_seek) SYM(vf, ov_read) SYM(vf, ov_clear) }
    if (h == TOK_MPG) { SYM(mp, mpg123_init) SYM(mp, mpg123_exit) SYM(mp, mpg123_new) SYM(mp, mpg123_delete) SYM(mp, mpg123_format_none)
                        SYM(mp, mpg123_format) SYM(mp, mpg123_open_feed) SYM(mp, mpg123_feed) SYM(mp, mpg123_decode) SYM(mp, mpg123_read) SYM(mp, mpg123_getformat) }
    dl_err = "symbol not found"; RET32(c, 0);
}
S(_dlclose){ RET32(c, 0); }
S(_dlerror){ RET32(c, dl_err ? gstrdup_host(dl_err) : 0); dl_err = 0; }
