#include <unistd.h>
/* Steamworks bridge, dl*, Carbon/Nav, fgetpos/fsetpos, system. */
#define _GNU_SOURCE
#include "rt.h"
#include <stdlib.h>
#include <dlfcn.h>
#define S(name) void shim##name(CPU *c)
#define A(n) ARG32(c,n)

/* ---------------- Steamworks ----------------
   The shipping build forwards the init/restart/callback-pump calls to the real arm64 libsteam_api (found via
   $TIG_STEAM_LIB or the default library name). If it cannot be loaded or Steam is not running, SteamAPI_Init
   fails exactly as in the original, and the game reports "Steam must be running".
   Interface objects (SteamUserStats/SteamUtils/SteamClient) are given guest vtables whose methods currently
   return 0 (achievements are not forwarded yet). */
static void *steam_lib; static int steam_tried;
static void *steam_sym(const char *n){
    if (!steam_tried) { steam_tried = 1; const char *p = getenv("TIG_STEAM_LIB"); steam_lib = dlopen(p ? p : "libsteam_api.dylib", RTLD_NOW);
        if (!steam_lib) fprintf(stderr, "[steam] could not load %s: %s\n  -> set TIG_STEAM_LIB to an arm64 libsteam_api.dylib\n", p ? p : "libsteam_api.dylib", dlerror());
        else fprintf(stderr, "[steam] loaded %s\n", p ? p : "libsteam_api.dylib"); }
    return steam_lib ? dlsym(steam_lib, n) : 0;
}
#ifdef TIG_TEST_HARNESS
/* Test double used ONLY by the headless CI binary (no window, no audio, nothing rendered). It lets the lifted
   game's own code be exercised past its Steam gate on machines without Steam. Never compiled into tig_recomp. */
#define STEAM_TEST_DOUBLE 1
#endif
S(_SteamAPI_Init){
#ifdef STEAM_TEST_DOUBLE
    RET32(c, 1);
#else
    /* Old SDKs export SteamAPI_Init; SDK >= 1.59 only exports SteamAPI_InitFlat (SteamAPI_Init became an inline wrapper). */
    int r = 0;
    int (*f)(void) = steam_sym("SteamAPI_Init");
    if (f) r = f() & 0xff;
    else {
        int (*ff)(char*) = steam_sym("SteamAPI_InitFlat"); char msg[1024] = {0};
        if (ff) { int rr = ff(msg); r = (rr == 0); if (rr) fprintf(stderr, "[steam] SteamAPI_InitFlat -> %d: %s\n", rr, msg); }
        else fprintf(stderr, "[steam] library exports neither SteamAPI_Init nor SteamAPI_InitFlat (wrong file?)\n");
    }
    fprintf(stderr, "[steam] init %s (SteamAppId=%s)\n", r ? "OK" : "FAILED", getenv("SteamAppId") ? getenv("SteamAppId") : "unset");
    RET32(c, r);
#endif
}
S(_SteamAPI_RestartAppIfNecessary){
#ifdef STEAM_TEST_DOUBLE
    RET32(c, 0);
#else
    int (*f)(uint32_t) = steam_sym("SteamAPI_RestartAppIfNecessary"); RET32(c, f ? (f(A(0)) & 0xff) : 0);
#endif
}
S(_SteamAPI_RunCallbacks){ void (*f)(void) = steam_sym("SteamAPI_RunCallbacks"); if (f) f(); }
S(_SteamAPI_Shutdown){ void (*f)(void) = steam_sym("SteamAPI_Shutdown"); if (f) f(); }
S(_SteamAPI_RegisterCallback){ }     /* TODO: proxy guest CCallbackBase objects to the host library */
S(_SteamAPI_UnregisterCallback){ }
static void zero_method(CPU *c){ RET32(c, 0); }
static uint32_t iface(void){                         /* object with a vtable of 128 no-op methods */
    uint32_t vt = gmalloc(128*4), obj = gmalloc(16); uint32_t m = rt_synth("steam_noop", zero_method);
    for (int i = 0; i < 128; i++) st32(vt + 4*i, m); st32(obj, vt); return obj;
}
S(_SteamClient){ static uint32_t o; if(!o) o = iface(); RET32(c, o); }
S(_SteamUserStats){ static uint32_t o; if(!o) o = iface(); RET32(c, o); }
S(_SteamUtils){ static uint32_t o; if(!o) o = iface(); RET32(c, o); }

/* ---------------- Carbon / Nav folder-chooser dialog (custom level folder) ----------------
   The game's sequence: NavGetDefaultDialogCreationOptions(&opts); NavCreateChooseFolderDialog(&opts,0,0,0,&dlg);
   NavDialogRun(dlg); NavDialogGetReply(dlg,&reply); if reply.validRecord: AEGetNthPtr(&reply.selection,1,'fsrf',..,&fsref,80,..);
   FSRefMakePath(&fsref, buf, 256). We show a native NSOpenPanel in NavDialogRun, fake the reply record, and smuggle the
   chosen path through the 80-byte "FSRef" as {'TIGP', index into a host path table}. */
extern int gpu_choose_folder(char *out, int n);
static char nav_path[1024]; static int nav_ok;
#define FSREF_MAGIC 0x50474954u      /* "TIGP" */
S(_NavGetDefaultDialogCreationOptions){ fprintf(stderr,"[nav] GetDefaultDialogCreationOptions\n"); RET32(c, 0); }
S(_NavCreateChooseFolderDialog){ fprintf(stderr,"[nav] CreateChooseFolderDialog\n"); if (A(4)) st32(A(4), 0x71770001u); RET32(c, 0); }
#include <time.h>
volatile uint64_t tig_focus_guard_until_ms;      /* SDL focus/visibility events are dropped until this time (see SDL_PollEvent) */
static uint64_t now_ms(void){ struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000; }
S(_NavDialogRun){ nav_path[0] = 0; tig_focus_guard_until_ms = ~(uint64_t)0;
    nav_ok = gpu_choose_folder(nav_path, sizeof nav_path) && nav_path[0]; tig_focus_guard_until_ms = now_ms() + 2500; fprintf(stderr, "[nav] folder dialog: %s%s\n", nav_ok ? "chose " : "cancelled", nav_ok ? nav_path : ""); RET32(c, 0); }
S(_NavDialogGetReply){
    fprintf(stderr,"[nav] DialogGetReply (ok=%d)\n", nav_ok);
    uint32_t r = A(1); memset(GPTR(r), 0, 32);
    G[r+2] = nav_ok ? 1 : 0;                     /* validRecord */
    st32(r+6, 0x6c697374u);                      /* selection.descriptorType = 'list' (unaligned, mac68k packing) */
    st32(r+10, 0x71770002u);                     /* selection.dataHandle (opaque token) */
    RET32(c, 0);
}
S(_NavDisposeReply){ fprintf(stderr,"[nav] DisposeReply\n"); RET32(c, 0); }
S(_NavDialogDispose){ fprintf(stderr,"[nav] DialogDispose\n"); }
S(_AEGetNthPtr){
    /* (desc, index, desiredType, &actualType, &keyword, buf, bufSize, &actualSize) */
    fprintf(stderr,"[nav] AEGetNthPtr idx=%u\n", A(1));
    if (!nav_ok || A(1) != 1 || !A(5)) { RET32(c, (uint32_t)-1728); return; }       /* errAENoSuchObject */
    st32(A(5), FSREF_MAGIC); st32(A(5)+4, 1);
    if (A(3)) st32(A(3), A(2)); if (A(7)) st32(A(7), 8);
    RET32(c, 0);
}
S(_FSRefMakePath){
    /* (const FSRef*, UInt8 *path, UInt32 maxPathSize) */
    fprintf(stderr,"[nav] FSRefMakePath\n");
    if (ld32(A(0)) != FSREF_MAGIC || !nav_ok || !A(1) || !A(2)) { RET32(c, (uint32_t)-50); return; }       /* paramErr */
    size_t n = strlen(nav_path); if (n + 1 > A(2)) { RET32(c, (uint32_t)-5011); return; }                     /* buffer too small */
    memcpy(GPTR(A(1)), nav_path, n + 1); RET32(c, 0);
}

/* ---------------- libc stragglers ---------------- */
S(_system_UNIX2003){ RET32(c, (uint32_t)-1); }
extern FILE *rt_file(uint32_t);
S(_fgetpos){ FILE *f = rt_file(A(0)); if (!f) { RET32(c,(uint32_t)-1); return; } int64_t p = ftello(f); st32(A(1),(uint32_t)p); st32(A(1)+4,(uint32_t)((uint64_t)p>>32)); RET32(c,0); }
S(_fsetpos){ FILE *f = rt_file(A(0)); if (!f) { RET32(c,(uint32_t)-1); return; } int64_t p = (int64_t)(((uint64_t)ld32(A(1)+4)<<32)|ld32(A(1))); RET32(c, fseeko(f,p,SEEK_SET)); }
