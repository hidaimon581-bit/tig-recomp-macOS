/* SDL2 + SDL_image shims. Guest structs (32-bit layout) are marshalled field by field; host objects
   (SDL_Window*, contexts, controllers, ...) are given 32-bit tokens. Build with -DTIG_HAVE_SDL2 for the real
   backend (window/input/timing via SDL2, rendering via Metal); without it everything runs headless. */
#define _GNU_SOURCE
#include "rt.h"
#include "gpu.h"
#include <stdlib.h>
#include <unistd.h>
#include <time.h>
#include <pthread.h>
#ifdef TIG_HAVE_SDL2
#include <SDL.h>
#include <SDL_metal.h>
#include <SDL_syswm.h>
#endif

#define S(name) void shim##name(CPU *c)
#define A(n) ARG32(c,n)

int rt_headless = 1;
extern void gl1_swap(void);
static unsigned swaps, loop_swaps; static int polled; static unsigned headless_max_frames = 0;       /* TIG_HEADLESS_FRAMES: then SDL_QUIT is delivered */
static int win_w = 1280, win_h = 800;
static uint64_t now_ms(void){ struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t); return (uint64_t)t.tv_sec*1000+t.tv_nsec/1000000; }
static uint64_t t0;

/* ---- init / timing ---- */
S(_SDL_Init){
    t0 = now_ms(); const char *e = getenv("TIG_HEADLESS_FRAMES"); if (e) headless_max_frames = (unsigned)atoi(e);
#ifdef TIG_HAVE_SDL2
    rt_headless = 0; RET32(c, SDL_Init(A(0)));
#else
    RET32(c, 0);
#endif
}
S(_SDL_QuitSubSystem){ }
S(_SDL_SetHint){ RET32(c, 1); }
S(_SDL_Delay){ usleep(A(0) * 1000u); }
S(_SDL_GetTicks){ RET32(c, (uint32_t)(now_ms() - t0)); }

/* ---- display modes: SDL_DisplayMode = {u32 format; int w,h,refresh; void *driverdata} (20 bytes guest) ---- */
static void put_mode(uint32_t p, uint32_t fmt, int w, int h, int hz){ st32(p,fmt); st32(p+4,w); st32(p+8,h); st32(p+12,hz); st32(p+16,0); }
S(_SDL_GetNumDisplayModes){
#ifdef TIG_HAVE_SDL2
    RET32(c, SDL_GetNumDisplayModes((int)A(0)));
#else
    RET32(c, 3);
#endif
}
static int mode_of(int disp, int idx, int cur, uint32_t out){
#ifdef TIG_HAVE_SDL2
    SDL_DisplayMode m; int r = cur==1 ? SDL_GetCurrentDisplayMode(disp,&m) : cur==2 ? SDL_GetDesktopDisplayMode(disp,&m) : SDL_GetDisplayMode(disp,idx,&m);
    if (!r) put_mode(out, m.format, m.w, m.h, m.refresh_rate); return r;
#else
    static const int W[3]={1710,1280,1024}, H[3]={1068,800,768}; (void)disp; if (cur) idx=0; if(idx<0||idx>2) return -1;
    put_mode(out, 0x16462004, W[idx], H[idx], 60); return 0;
#endif
}
S(_SDL_GetDisplayMode){ RET32(c, mode_of((int)A(0),(int)A(1),0,A(2))); }
S(_SDL_GetCurrentDisplayMode){ RET32(c, mode_of((int)A(0),0,1,A(1))); }
S(_SDL_GetDesktopDisplayMode){ RET32(c, mode_of((int)A(0),0,2,A(1))); }

/* ---- window / GL context (the "GL context" is a Metal layer in the real backend) ---- */
typedef struct { void *sdl; int w, h; void *view; } Win;
S(_SDL_CreateWindow){
    Win *w = calloc(1,sizeof *w); w->w=(int)A(3); w->h=(int)A(4); win_w=w->w; win_h=w->h;
#ifdef TIG_HAVE_SDL2
    uint32_t fl = (A(5) & ~(uint32_t)SDL_WINDOW_OPENGL) | SDL_WINDOW_METAL | SDL_WINDOW_ALLOW_HIGHDPI;
    w->sdl = SDL_CreateWindow(GPTR(A(0)), (int)A(1), (int)A(2), w->w, w->h, fl);
    if (!w->sdl) { fprintf(stderr,"SDL_CreateWindow: %s\n", SDL_GetError()); free(w); RET32(c,0); return; }
#endif
    RET32(c, rt_htok(w));
}
#define WIN(n) ((Win*)rt_hptr(A(n)))
S(_SDL_SetWindowFullscreen){
#ifdef TIG_HAVE_SDL2
    Win *w=WIN(0); if(w&&w->sdl) { RET32(c, SDL_SetWindowFullscreen(w->sdl, A(1))); return; }
#endif
    RET32(c, 0);
}
S(_SDL_SetWindowPosition){
#ifdef TIG_HAVE_SDL2
    Win *w=WIN(0); if(w&&w->sdl) SDL_SetWindowPosition(w->sdl,(int)A(1),(int)A(2));
#endif
}
S(_SDL_SetWindowSize){
    Win *w=WIN(0); if(w){ w->w=(int)A(1); w->h=(int)A(2); win_w=w->w; win_h=w->h;
#ifdef TIG_HAVE_SDL2
    if(w->sdl) SDL_SetWindowSize(w->sdl,w->w,w->h);
#endif
    }
}
S(_SDL_MinimizeWindow){
#ifdef TIG_HAVE_SDL2
    Win *w=WIN(0); if(w&&w->sdl) SDL_MinimizeWindow(w->sdl);
#endif
}
#ifdef TIG_HAVE_SDL2
/* Several SDL calls must run on the main thread and can block forever on macOS when made from another thread. The game
   makes them from its background "open level" thread (SDL_RaiseWindow after the folder dialog, SDL_ShowCursor), so
   off-thread calls are queued here and applied by the main thread at its next SDL_PollEvent. */
static pthread_t main_thr; static volatile int cursor_pending = -1; static void * volatile raise_pending;
__attribute__((constructor)) static void note_main_thread(void){ main_thr = pthread_self(); }
static int on_main_thread(void){ return pthread_equal(pthread_self(), main_thr); }
static void apply_pending_cursor(void){
    int p = cursor_pending; if (p >= 0) { cursor_pending = -1; SDL_ShowCursor(p); }
    void *w = raise_pending; if (w) { raise_pending = 0; SDL_RaiseWindow((SDL_Window *)w); }
}
#endif
S(_SDL_RaiseWindow){
#ifdef TIG_HAVE_SDL2
    Win *w=WIN(0); if(w&&w->sdl) { if (on_main_thread()) SDL_RaiseWindow(w->sdl); else raise_pending = w->sdl; }
#endif
}
S(_SDL_RestoreWindow){
#ifdef TIG_HAVE_SDL2
    Win *w=WIN(0); if(w&&w->sdl) SDL_RestoreWindow(w->sdl);
#endif
}
S(_SDL_GL_CreateContext){
    Win *w = WIN(0); if(!w){ RET32(c,0); return; }
    void *layer = 0;
#ifdef TIG_HAVE_SDL2
    w->view = SDL_Metal_CreateView(w->sdl); layer = SDL_Metal_GetLayer(w->view);
    int dw, dh; SDL_Metal_GetDrawableSize(w->sdl,&dw,&dh); gpu_init(layer, dw, dh);
#else
    gpu_init(0, w->w, w->h);
#endif
    RET32(c, rt_htok(w));      /* the context token is the window itself */
}
S(_SDL_GL_DeleteContext){ }
S(_SDL_GL_MakeCurrent){ RET32(c, 0); }
S(_SDL_GL_SetSwapInterval){ RET32(c, 0); }
S(_SDL_GL_GetDrawableSize){
    Win *w=WIN(0); int dw = w?w->w:win_w, dh = w?w->h:win_h;
#ifdef TIG_HAVE_SDL2
    if (w&&w->sdl) SDL_Metal_GetDrawableSize(w->sdl,&dw,&dh);
#endif
    if (A(1)) st32(A(1),dw); if (A(2)) st32(A(2),dh);
}
S(_SDL_GL_SwapWindow){ gl1_swap(); swaps++; if (polled) loop_swaps++;
    if (rt_headless) usleep(16000);          /* headless: emulate a 60 Hz display so the game's real-time timestep advances */
}
S(_SDL_ShowCursor){
#ifdef TIG_HAVE_SDL2
    int tgl = (int)A(0);
    if (on_main_thread()) { apply_pending_cursor(); RET32(c, (uint32_t)SDL_ShowCursor(tgl)); }
    else { if (tgl >= 0) cursor_pending = tgl ? 1 : 0; RET32(c, 1); }      /* SDL_QUERY from another thread: report "shown" */
#else
    RET32(c, 1);
#endif
}

/* SDL_SysWMinfo: {u8 major,minor,patch; pad} subsystem@4 (COCOA=4) info.cocoa.window@8 */
S(_SDL_GetWindowWMInfo){
    uint32_t p = A(1); st32(p+4, 4); st32(p+8, A(0)); RET32(c, 1);      /* the "NSWindow" is the window token */
}
extern int gpu_native_window_msg(void *sdl_window, const char *selector);
S(_objc_msgSend){
    /* the game sends a zero-argument message (selector name is a C string in its image) to the NSWindow */
    Win *w = rt_hptr(A(0)); const char *sel = GPTR(A(1)); RET32(c, 0);
#ifdef TIG_HAVE_SDL2
    if (w && w->sdl) RET32(c, (uint32_t)gpu_native_window_msg(w->sdl, sel));
#else
    (void)w; (void)sel;
#endif
}

/* ---- events: the common SDL_Event variants contain no pointers, so the 56-byte layout is identical ---- */
static int quit_sent;
typedef struct { unsigned frame; uint32_t sym, scan; int down; int done; } KeyEv;
static KeyEv kev[256]; static int nkev, kev_init;
static void kev_load(void){
    kev_init = 1; const char *e = getenv("TIG_HEADLESS_KEYS"); if (!e) return;       /* "frame:key[:hold],..." */
    static const struct { const char *n; uint32_t sym, scan; } T[] = { {"return",13,40},{"enter",13,40},{"escape",27,41},{"space",32,44},
        {"up",0x40000052,82},{"down",0x40000051,81},{"left",0x40000050,80},{"right",0x4000004f,79},{"lctrl",0x400000e0,224} };
    char *buf = strdup(e), *tok, *sv = 0;
    for (tok = strtok_r(buf, ",", &sv); tok && nkev < 250; tok = strtok_r(0, ",", &sv)) {
        unsigned fr = 0, hold = 3; char key[32] = {0}; if (sscanf(tok, "%u:%31[^:]:%u", &fr, key, &hold) < 2) continue;
        if (!strcmp(key, "focuslost") || !strcmp(key, "focusgain")) {     /* window events: {frame, sym=SDL_WINDOWEVENT subtype, scan=0, down=2} */
            kev[nkev++] = (KeyEv){ fr, !strcmp(key, "focuslost") ? 13u : 12u, 0, 2, 0 }; continue; }
        for (unsigned i = 0; i < sizeof T / sizeof *T; i++) if (!strcmp(key, T[i].n)) {
            kev[nkev++] = (KeyEv){ fr, T[i].sym, T[i].scan, 1, 0 }; kev[nkev++] = (KeyEv){ fr + hold, T[i].sym, T[i].scan, 0, 0 }; }
    }
    free(buf);
}
S(_SDL_PollEvent){
#ifdef TIG_HAVE_SDL2
    SDL_Event e; int r;
    apply_pending_cursor();
    static int guard_seen;
    extern volatile uint64_t tig_focus_guard_until_ms;
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); uint64_t nowms = (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
    int guarded = nowms < tig_focus_guard_until_ms;
    if (guarded) guard_seen = 1;
    if (!guarded && guard_seen) {
        /* The folder picker is gone. The game was kept in the dark about focus changes meanwhile; make sure it is un-paused
           now (it pauses on FOCUS_LOST and only resumes on FOCUS_GAINED) if our window really has the keyboard focus. */
        guard_seen = 0;
        SDL_Window *fw = SDL_GetKeyboardFocus();
        fprintf(stderr, "[evt] picker finished; window %s focus -> sending FOCUS_GAINED to the game\n", fw ? "has" : "lacks");
        if (fw) { memset(&e, 0, sizeof e); e.type = SDL_WINDOWEVENT; e.window.windowID = SDL_GetWindowID(fw); e.window.event = SDL_WINDOWEVENT_FOCUS_GAINED; r = 1; goto deliver; }
    }
    for (;;) {      /* While the native folder picker is up (and briefly after), the game must not see the window lose/regain focus: it pauses itself and never resumes */
        r = SDL_PollEvent(&e);
        if (!r) break;
        if (e.type == SDL_WINDOWEVENT) fprintf(stderr, "[evt] window event %d%s\n", e.window.event, guarded ? " (dropped)" : "");
        if (guarded && (e.type == SDL_APP_WILLENTERBACKGROUND || e.type == SDL_APP_DIDENTERBACKGROUND ||
            e.type == SDL_APP_WILLENTERFOREGROUND || e.type == SDL_APP_DIDENTERFOREGROUND ||
            (e.type == SDL_WINDOWEVENT && (e.window.event == SDL_WINDOWEVENT_FOCUS_GAINED || e.window.event == SDL_WINDOWEVENT_FOCUS_LOST ||
             e.window.event == SDL_WINDOWEVENT_MINIMIZED || e.window.event == SDL_WINDOWEVENT_HIDDEN || e.window.event == SDL_WINDOWEVENT_RESTORED)))) continue;
        break;
    }
    deliver:;
    if (r && A(0)) { memset(GPTR(A(0)),0,56); memcpy(GPTR(A(0)),&e,sizeof e < 56 ? sizeof e : 56); } RET32(c, r);
#else
    polled = 1;      /* the game polls events only once its real main loop runs; count frames from then on */
    if (!kev_init) kev_load();
    for (int i = 0; i < nkev; i++) if (!kev[i].done && loop_swaps >= kev[i].frame) {           /* deliver one scripted key event */
        kev[i].done = 1; memset(GPTR(A(0)),0,56);
        if (kev[i].down == 2) { st32(A(0), 0x200); G[A(0)+12] = (uint8_t)kev[i].sym; RET32(c,1); return; }
        st32(A(0), kev[i].down ? 0x300 : 0x301); G[A(0)+12] = kev[i].down; G[A(0)+13] = 0;
        st32(A(0)+16, kev[i].scan); st32(A(0)+20, kev[i].sym); RET32(c,1); return; }
    if (headless_max_frames && loop_swaps >= headless_max_frames && !quit_sent) { quit_sent = 1; if (A(0)) { memset(GPTR(A(0)),0,56); st32(A(0),0x100); } RET32(c,1); return; }
    RET32(c, 0);
#endif
}
S(_SDL_GetMouseState){
    int x=0,y=0; uint32_t b=0;
#ifdef TIG_HAVE_SDL2
    b = SDL_GetMouseState(&x,&y);
#endif
    if(A(0)) st32(A(0),x); if(A(1)) st32(A(1),y); RET32(c,b);
}
S(_SDL_NumJoysticks){
#ifdef TIG_HAVE_SDL2
    RET32(c, SDL_NumJoysticks());
#else
    RET32(c, 0);
#endif
}
S(_SDL_IsGameController){
#ifdef TIG_HAVE_SDL2
    RET32(c, SDL_IsGameController((int)A(0)));
#else
    RET32(c, 0);
#endif
}
S(_SDL_GameControllerOpen){
#ifdef TIG_HAVE_SDL2
    RET32(c, rt_htok(SDL_GameControllerOpen((int)A(0))));
#else
    RET32(c, 0);
#endif
}
S(_SDL_GameControllerGetJoystick){
#ifdef TIG_HAVE_SDL2
    RET32(c, rt_htok(SDL_GameControllerGetJoystick(rt_hptr(A(0)))));
#else
    RET32(c, 0);
#endif
}
S(_SDL_JoystickInstanceID){
#ifdef TIG_HAVE_SDL2
    RET32(c, (uint32_t)SDL_JoystickInstanceID(rt_hptr(A(0))));
#else
    RET32(c, 0);
#endif
}
S(_SDL_ShowSimpleMessageBox){
    fprintf(stderr,"[SDL message box] %s: %s\n", GPTR(A(1)), GPTR(A(2)));
#ifdef TIG_HAVE_SDL2
    SDL_ShowSimpleMessageBox(A(0), GPTR(A(1)), GPTR(A(2)), NULL);
#endif
    RET32(c, 0);
}

/* ---- threads: guest code runs on its own CPU + guest stack ---- */
typedef struct { uint32_t fn, data; int ret; pthread_t th; } SThread;
static void *sthread_main(void *p){
    SThread *t=p; CPU cpu; memset(&cpu,0,sizeof cpu);
    uint32_t stk=gmalloc(1<<20); cpu.r[4]=stk+(1<<20)-64; uint32_t a[1]={t->data};
    t->ret=(int)guest_invoke(&cpu,t->fn,1,a);
    fprintf(stderr, "[thr] SDL thread fn=0x%x returned %d (%s)\n", t->fn, t->ret, cpu.unwind ? "EXCEPTION ESCAPED the thread" : "normal");
    return 0;
}
S(_SDL_CreateThread){
    SThread *t=calloc(1,sizeof *t); t->fn=A(0); t->data=A(2);
    pthread_create(&t->th,0,sthread_main,t); RET32(c, rt_htok(t));
}
S(_SDL_WaitThread){ SThread *t=rt_hptr(A(0)); if(t){ pthread_join(t->th,0); if(A(1)) st32(A(1),(uint32_t)t->ret); } }

/* ---- SDL_image / surfaces: SDL_Surface {flags,format*,w,h,pitch,pixels,...} (60 B), SDL_PixelFormat (48 B) ---- */
S(_IMG_Load){
    int w,h; uint8_t *px = png_decode_rgba(GPTR(A(0)), &w, &h);
    if (!px) { RET32(c, 0); return; }
    uint32_t pix = gmalloc((uint32_t)w*h*4); memcpy(G+pix, px, (size_t)w*h*4); free(px);
    uint32_t fmt = gmalloc(48), s = gmalloc(60); memset(G+fmt,0,48); memset(G+s,0,60);
    st32(fmt, 0x16762004);                                   /* SDL_PIXELFORMAT_ABGR8888: bytes R,G,B,A */
    G[fmt+8]=32; G[fmt+9]=4; st32(fmt+12,0xff); st32(fmt+16,0xff00); st32(fmt+20,0xff0000); st32(fmt+24,0xff000000u); st32(fmt+44,1);
    st32(s+4,fmt); st32(s+8,w); st32(s+12,h); st32(s+16,w*4); st32(s+20,pix); st32(s+44,0); st32(s+36,0); st32(s+40,0); st32(s+44,w); st32(s+48,h); st32(s+56,1);
    RET32(c, s);
}
S(_SDL_FreeSurface){ uint32_t s=A(0); if(!s) return; gfree(ld32(s+20)); gfree(ld32(s+4)); gfree(s); }
