/* OpenAL shims. OpenAL's ids/enums/floats are 32-bit on both sides, so the real path (-DTIG_HAVE_OPENAL,
   macOS: the system OpenAL framework) forwards directly, converting only pointers and device/context
   handles. Headless mode keeps a minimal fake (buffers/sources/queues) so the game's audio code runs. */
#define _GNU_SOURCE
#include "rt.h"
#include <stdlib.h>
#ifdef TIG_HAVE_OPENAL
#ifdef __APPLE__
#include <OpenAL/al.h>
#include <OpenAL/alc.h>
#else
#include <AL/al.h>
#include <AL/alc.h>
#endif
#endif

#define S(name) void shim##name(CPU *c)
#define A(n) ARG32(c,n)
#define AL_SOURCE_STATE 0x1010
#define AL_BUFFERS_QUEUED 0x1015
#define AL_BUFFERS_PROCESSED 0x1016
#define AL_STOPPED 0x1014
#define AL_PLAYING 0x1012

static uint32_t gstr(const char *s){ static char *keys[32]; static uint32_t vals[32]; static int n;
    for(int i=0;i<n;i++) if(!strcmp(keys[i],s)) return vals[i]; if(n>=32) return 0; keys[n]=strdup(s); return vals[n++]=gstrdup_host(s); }

static int atr = -1;   /* TIG_TRACE_AUDIO=1 logs the music-relevant OpenAL calls */
#define T(...) do { if (atr < 0) atr = getenv("TIG_TRACE_AUDIO") != 0; if (atr) fprintf(stderr, "[al] " __VA_ARGS__); } while (0)

#ifdef TIG_HAVE_OPENAL
/* Big static buffers. The game decodes each music track into ONE OpenAL buffer. practicetrack.ogg decodes to 18 MB,
   the only track over 16 MiB, and that buffer stays silent on macOS. Buffers above the threshold are kept as several
   smaller real buffers instead (TIG_AL_SPLIT=<bytes> changes the threshold).
   macOS's OpenAL is also unreliable when one source switches between a single buffer and a queue, or restarts a
   queue that has played. So the parts never touch the game's own source: while the game has a big buffer attached
   to a source, a private "proxy" source plays the parts, and play/pause/stop/rewind, state queries and gain on the
   game's source are redirected to it. Every play from the start re-queues the parts on the proxy from scratch. */
typedef struct { ALuint id; ALuint parts[32]; int n; } VBuf;
static VBuf vbufs[16];
static struct { ALuint src, proxy; VBuf *v; } px[8];       /* game source -> proxy source playing a big buffer */
static ALenum saved_err;
static void keep_err(void){ ALenum e = alGetError(); if (e && !saved_err) saved_err = e; }
static VBuf *vbuf_of(ALuint id){ if (!id) return 0; for (int i = 0; i < 16; i++) if (vbufs[i].n && vbufs[i].id == id) return &vbufs[i]; return 0; }
static int px_of(ALuint src){ for (int i = 0; i < 8; i++) if (px[i].v && px[i].src == src) return i; return -1; }
static void proxy_clear(ALuint p){
    alSourceStop(p); ALint n = 0; alGetSourcei(p, 0x1016 /* AL_BUFFERS_PROCESSED */, &n);
    while (n-- > 0) { ALuint b; alSourceUnqueueBuffers(p, 1, &b); }
    alSourcei(p, 0x1009, 0);
}
static void proxy_restart(int i){                          /* stop, empty, queue all parts from the start (no play) */
    keep_err(); proxy_clear(px[i].proxy); alSourceQueueBuffers(px[i].proxy, px[i].v->n, px[i].v->parts); alGetError();
    T("re-queued %d parts on proxy %u (for source %u)\n", px[i].v->n, px[i].proxy, px[i].src);
}
static void proxy_detach(ALuint src){
    int i = px_of(src); if (i < 0) return;
    keep_err(); proxy_clear(px[i].proxy); alGetError(); px[i].v = 0;
    T("big buffer detached from source %u\n", src);
}
static void proxy_attach(ALuint src, VBuf *v){
    int i = px_of(src);
    if (i < 0) for (i = 0; i < 8 && px[i].v; i++) ;
    if (i == 8) return;
    keep_err();
    if (!px[i].proxy || px[i].src != src) { if (px[i].proxy) alDeleteSources(1, &px[i].proxy); alGenSources(1, &px[i].proxy); }
    px[i].src = src; px[i].v = v;
    ALfloat g = 1; alGetSourcef(src, 0x100A /* AL_GAIN */, &g); alSourcef(px[i].proxy, 0x100A, g);
    ALint rel = 0; alGetSourcei(src, 0x202 /* AL_SOURCE_RELATIVE */, &rel); alSourcei(px[i].proxy, 0x202, rel);
    alSourceStop(src); alSourcei(src, 0x1009, 0);           /* the game's source itself stays silent and empty */
    alGetError();
    T("big buffer %u attached to source %u via proxy %u\n", v->id, src, px[i].proxy);
    proxy_restart(i);
}
static void vbuf_free(VBuf *v){
    for (int i = 0; i < 8; i++) if (px[i].v == v) proxy_detach(px[i].src);
    keep_err(); alDeleteBuffers(v->n, v->parts); alGetError(); v->n = 0; v->id = 0;
}
static uint32_t split_threshold(void){ static uint32_t t; if (!t) { const char *e = getenv("TIG_AL_SPLIT"); t = e ? (uint32_t)strtoul(e, 0, 0) : 16u << 20; if (!t) t = 16u << 20; } return t; }
static int vbuf_data(ALuint id, ALenum fmt, const uint8_t *data, uint32_t size, ALsizei freq){
    if (size <= split_threshold()) return 0;
    int fb = fmt == 0x1100 ? 1 : fmt == 0x1103 ? 4 : 2;          /* bytes per sample frame */
    uint32_t chunk = (4u << 20) / fb * fb; int n = (int)((size + chunk - 1) / chunk); if (n > 32) return 0;
    VBuf *v = vbuf_of(id); if (v) vbuf_free(v);
    for (int i = 0; i < 16 && !v; i++) if (!vbufs[i].n) v = &vbufs[i]; if (!v) return 0;
    keep_err();
    alGenBuffers(n, v->parts);
    for (int i = 0; i < n; i++) { uint32_t off = (uint32_t)i * chunk, len = size - off < chunk ? size - off : chunk; alBufferData(v->parts[i], fmt, data + off, (ALsizei)len, freq); }
    ALenum e = alGetError();
    if (e) { alDeleteBuffers(n, v->parts); alGetError(); T("split of buffer %u failed (0x%x)\n", id, e); return 0; }
    v->id = id; v->n = n; T("buffer %u: %u bytes, stored as %d parts\n", id, size, n);
    return 1;
}
S(_alcOpenDevice){ RET32(c, rt_htok(alcOpenDevice(A(0)?GPTR(A(0)):0))); }
S(_alcCloseDevice){ RET32(c, alcCloseDevice(rt_hptr(A(0)))); }
S(_alcCreateContext){ RET32(c, rt_htok(alcCreateContext(rt_hptr(A(0)), A(1)?(const ALCint*)GPTR(A(1)):0))); }
S(_alcDestroyContext){ alcDestroyContext(rt_hptr(A(0))); }
S(_alcMakeContextCurrent){ RET32(c, alcMakeContextCurrent(rt_hptr(A(0)))); }
S(_alcGetCurrentContext){ RET32(c, rt_htok(alcGetCurrentContext())); }
S(_alcGetContextsDevice){ RET32(c, rt_htok(alcGetContextsDevice(rt_hptr(A(0))))); }
S(_alcGetError){ RET32(c, alcGetError(rt_hptr(A(0)))); }
S(_alcIsExtensionPresent){ RET32(c, alcIsExtensionPresent(rt_hptr(A(0)), GPTR(A(1)))); }
S(_alcGetString){ const char *s=alcGetString(rt_hptr(A(0)),A(1)); RET32(c, s?gstr(s):0); }
S(_alcGetProcAddress){ RET32(c, 0); }
S(_alGetError){ ALenum e = saved_err ? saved_err : alGetError(); saved_err = 0; if (e) T("GetError -> 0x%x\n", e); RET32(c, e); }
S(_alIsExtensionPresent){ RET32(c, alIsExtensionPresent(GPTR(A(0)))); }
S(_alGetEnumValue){ RET32(c, alGetEnumValue(GPTR(A(0)))); }
S(_alGenBuffers){ alGenBuffers((ALsizei)A(0),(ALuint*)GPTR(A(1))); T("GenBuffers -> %u\n", ld32(A(1))); }
S(_alDeleteBuffers){ T("DeleteBuffers %u\n", ld32(A(1))); for (uint32_t i = 0; i < A(0); i++) { VBuf *v = vbuf_of(ld32(A(1)+4*i)); if (v) vbuf_free(v); } alDeleteBuffers((ALsizei)A(0),(const ALuint*)GPTR(A(1))); }
S(_alIsBuffer){ RET32(c, alIsBuffer(A(0))); }
S(_alBufferData){ T("BufferData buf=%u fmt=0x%x size=%u freq=%u\n",A(0),A(1),A(3),A(4)); if (vbuf_data(A(0),A(1),(const uint8_t*)GPTR(A(2)),A(3),(ALsizei)A(4))) return; { VBuf *v = vbuf_of(A(0)); if (v) vbuf_free(v); } alBufferData(A(0),A(1),GPTR(A(2)),(ALsizei)A(3),(ALsizei)A(4)); }
S(_alGetBufferi){ alGetBufferi(A(0),A(1),(ALint*)GPTR(A(2))); }
S(_alGenSources){ alGenSources((ALsizei)A(0),(ALuint*)GPTR(A(1))); }
S(_alDeleteSources){ for (uint32_t i = 0; i < A(0); i++) { ALuint s = ld32(A(1)+4*i); int k = px_of(s); if (k >= 0) { proxy_detach(s); alDeleteSources(1, &px[k].proxy); px[k].proxy = 0; } } alDeleteSources((ALsizei)A(0),(const ALuint*)GPTR(A(1))); }
S(_alIsSource){ RET32(c, alIsSource(A(0))); }
S(_alSourcei){ if (A(1)==0x1009) { ALint st=0; alGetSourcei(A(0),0x1010,&st); T("Sourcei src=%u AL_BUFFER=%u (state 0x%x)\n",A(0),A(2),st); } if (A(1)==0x1009) { proxy_detach(A(0)); VBuf *v = vbuf_of(A(2)); if (v) { proxy_attach(A(0), v); return; } }
    { int k = px_of(A(0)); if (k >= 0 && A(1) != 0x1009) alSourcei(px[k].proxy, A(1), (ALint)A(2)); }
    alSourcei(A(0),A(1),(ALint)A(2)); }
S(_alSourcef){ T("Sourcef src=%u param=0x%x val=%g\n",A(0),A(1),ARGF(c,2)); alSourcef(A(0),A(1),ARGF(c,2)); int k = px_of(A(0)); if (k >= 0) alSourcef(px[k].proxy,A(1),ARGF(c,2)); }
S(_alSource3f){ alSource3f(A(0),A(1),ARGF(c,2),ARGF(c,3),ARGF(c,4)); int k = px_of(A(0)); if (k >= 0) alSource3f(px[k].proxy,A(1),ARGF(c,2),ARGF(c,3),ARGF(c,4)); }
S(_alListener3f){ alListener3f(A(0),ARGF(c,1),ARGF(c,2),ARGF(c,3)); }
S(_alGetSourcei){ int k = A(1) == AL_SOURCE_STATE ? px_of(A(0)) : -1; alGetSourcei(k >= 0 ? px[k].proxy : A(0),A(1),(ALint*)GPTR(A(2))); }
S(_alSourcePlay){ ALint b=0; alGetSourcei(A(0),0x1009,&b); T("SourcePlay %u (buffer %d)\n",A(0),b);
    int k = px_of(A(0)); if (k >= 0) { ALint st = 0; alGetSourcei(px[k].proxy, 0x1010, &st); if (st != 0x1013 /* not PAUSED: start over */) proxy_restart(k); alSourcePlay(px[k].proxy); return; }
    alSourcePlay(A(0)); }
S(_alSourcePause){ T("SourcePause %u\n",A(0)); int k = px_of(A(0)); alSourcePause(k >= 0 ? px[k].proxy : A(0)); }
S(_alSourceStop){ T("SourceStop %u\n",A(0)); int k = px_of(A(0)); alSourceStop(k >= 0 ? px[k].proxy : A(0)); }
S(_alSourceRewind){ T("SourceRewind %u\n",A(0)); int k = px_of(A(0)); if (k >= 0) { proxy_restart(k); return; } alSourceRewind(A(0)); }
S(_alSourceQueueBuffers){ alSourceQueueBuffers(A(0),(ALsizei)A(1),(const ALuint*)GPTR(A(2))); }
S(_alSourceUnqueueBuffers){ alSourceUnqueueBuffers(A(0),(ALsizei)A(1),(ALuint*)GPTR(A(2))); }
#else
/* ---- headless fake: models OpenAL object validity and source state closely enough to catch misuse ---- */
#define AL_BUFFER 0x1009
#define AL_INITIAL 0x1011
#define AL_PAUSED 0x1013
static uint32_t next_id = 1; static int queued[1024], err, bufok[4096], srcok[1024], srcstate[1024], srcbuf[1024];
static void seterr(int e){ if (!err) err = e; }
S(_alcOpenDevice){ RET32(c, 0xA1C0001); }
S(_alcCloseDevice){ RET32(c, 1); }
S(_alcCreateContext){ RET32(c, 0xA1C0002); }
S(_alcDestroyContext){ }
S(_alcMakeContextCurrent){ RET32(c, 1); }
S(_alcGetCurrentContext){ RET32(c, 0xA1C0002); }
S(_alcGetContextsDevice){ RET32(c, 0xA1C0001); }
S(_alcGetError){ RET32(c, 0); }
S(_alcIsExtensionPresent){ RET32(c, 0); }
S(_alcGetString){ RET32(c, gstr("Headless")); }
S(_alcGetProcAddress){ RET32(c, 0); }
S(_alGetError){ int e = err; err = 0; if (e) T("GetError -> 0x%x\n", e); RET32(c, (uint32_t)e); }
S(_alIsExtensionPresent){ RET32(c, 0); }
S(_alGetEnumValue){ const char *n=GPTR(A(0)); static const struct { const char *n; uint32_t v; } E[] = { {"AL_FORMAT_MONO8",0x1100},{"AL_FORMAT_MONO16",0x1101},{"AL_FORMAT_STEREO8",0x1102},{"AL_FORMAT_STEREO16",0x1103} };
    uint32_t v=0; for (unsigned i=0;i<sizeof E/sizeof *E;i++) if(!strcmp(n,E[i].n)) v=E[i].v; RET32(c, v); }
S(_alGenBuffers){ for(uint32_t i=0;i<A(0);i++){ uint32_t id=next_id++; bufok[id&4095]=1; st32(A(1)+4*i,id); T("GenBuffers -> %u\n", id); } }
S(_alDeleteBuffers){ for(uint32_t i=0;i<A(0);i++){ uint32_t id=ld32(A(1)+4*i); T("DeleteBuffers %u\n", id); if(!id) continue;
    for (int s=0;s<1024;s++) if (srcok[s] && srcbuf[s]==(int)id) { T("  ! buffer %u still attached to source %d\n", id, s); seterr(0xA004); return; }
    if(!bufok[id&4095]) { seterr(0xA001); return; } bufok[id&4095]=0; } }
S(_alIsBuffer){ RET32(c, A(0)==0 || bufok[A(0)&4095]); }
S(_alBufferData){ if (getenv("TIG_TRACE_AUDIO")) { int16_t *d=(int16_t*)GPTR(A(2)); uint32_t n=A(3)/2, nz=0; int pk=0; for(uint32_t i=0;i<n;i++){ int v=d[i]<0?-d[i]:d[i]; if(v>pk)pk=v; if(v>64)nz++; } T("  data peak=%d loud=%u/%u\n",pk,nz,n); }
    T("BufferData buf=%u fmt=0x%x size=%u freq=%u\n",A(0),A(1),A(3),A(4)); if(!bufok[A(0)&4095]) seterr(0xA001); }
S(_alGetBufferi){ st32(A(2),0); }
S(_alGenSources){ for(uint32_t i=0;i<A(0);i++){ uint32_t id=next_id++; srcok[id&1023]=1; srcstate[id&1023]=AL_INITIAL; st32(A(1)+4*i,id); } }
S(_alDeleteSources){ for(uint32_t i=0;i<A(0);i++) srcok[ld32(A(1)+4*i)&1023]=0; }
S(_alIsSource){ RET32(c, srcok[A(0)&1023]); }
S(_alSourcei){ uint32_t s=A(0)&1023; if (!srcok[s]) { seterr(0xA001); return; }
    if (A(1)==AL_BUFFER) { T("Sourcei src=%u AL_BUFFER=%u (state 0x%x)\n", A(0), A(2), srcstate[s]);
        if (srcstate[s]==AL_PLAYING || srcstate[s]==AL_PAUSED) { T("  ! AL_BUFFER set on a playing/paused source\n"); seterr(0xA004); return; }
        if (A(2) && !bufok[A(2)&4095]) { T("  ! AL_BUFFER set to invalid buffer %u\n", A(2)); seterr(0xA003); return; }
        srcbuf[s]=(int)A(2); queued[s]=0; } }
S(_alSourcef){ T("Sourcef src=%u param=0x%x val=%g\n",A(0),A(1),ARGF(c,2)); }
S(_alSource3f){ }
S(_alListener3f){ }
S(_alGetSourcei){ uint32_t src=A(0)&1023; int v = A(1)==AL_SOURCE_STATE ? srcstate[src] : (A(1)==AL_BUFFERS_QUEUED||A(1)==AL_BUFFERS_PROCESSED) ? queued[src] : 0; st32(A(2),(uint32_t)v); }
S(_alSourcePlay){ uint32_t s=A(0)&1023; T("SourcePlay %u (buffer %d)\n", A(0), srcbuf[s]); srcstate[s]=AL_PLAYING; }
S(_alSourcePause){ uint32_t s=A(0)&1023; T("SourcePause %u\n", A(0)); if (srcstate[s]==AL_PLAYING) srcstate[s]=AL_PAUSED; }
S(_alSourceStop){ uint32_t s=A(0)&1023; T("SourceStop %u\n", A(0)); srcstate[s]=AL_STOPPED; }
S(_alSourceRewind){ uint32_t s=A(0)&1023; T("SourceRewind %u\n", A(0)); srcstate[s]=AL_INITIAL; }
S(_alSourceQueueBuffers){ queued[A(0)&1023]+=(int)A(1); }
S(_alSourceUnqueueBuffers){ int *q=&queued[A(0)&1023]; *q-= (int)A(1); if(*q<0)*q=0; }
#endif
