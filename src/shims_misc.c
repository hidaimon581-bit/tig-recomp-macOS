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
   Stats, achievements and callbacks are bridged further below. */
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
/* ---- Steam interfaces: stats, achievements, callbacks ----
   The game was built against a 2013 Steamworks SDK and calls C++ interface objects (vtables). The arm64 library
   from a current SDK has different vtables, so each slot the game uses is forwarded to the equivalent function of
   the SDK's flat C API (SteamAPI_ISteamUserStats_*), which is stable across SDK versions.
   Callbacks: the game registers C++ CCallback objects (UserStatsReceived 1101, UserStatsStored 1102,
   UserAchievementStored 1103, GameOverlayActivated 331). The host library cannot call guest objects, so we use
   Steam's manual dispatch: each SteamAPI_RunCallbacks() pulls pending callbacks and runs the matching guest object.
   Callback structs use 4-byte packing on both i386 and arm64 macOS, so their bytes are copied unchanged.
   TIG_TRACE_STEAM=1 logs every call. */
static int steam_trace = -1;
#define ST(...) do { if (steam_trace < 0) steam_trace = getenv("TIG_TRACE_STEAM") != 0; if (steam_trace) fprintf(stderr, "[steam] " __VA_ARGS__); } while (0)
static void *any_sym(const char *const *names){ for (; *names; names++) { void *f = steam_sym(*names); if (f) return f; } return 0; }
static void *iface_ptr(const char *const *accessors){ void *(*f)(void) = any_sym(accessors); return f ? f() : 0; }
static void *user_stats(void){ static void *p; static const char *const n[] = { "SteamAPI_SteamUserStats_v013", "SteamAPI_SteamUserStats_v012", "SteamAPI_SteamUserStats_v011", 0 }; if (!p) p = iface_ptr(n); return p; }
static void *utils(void){ static void *p; static const char *const n[] = { "SteamAPI_SteamUtils_v010", "SteamAPI_SteamUtils_v009", 0 }; if (!p) p = iface_ptr(n); return p; }
static void *user(void){ static void *p; static const char *const n[] = { "SteamAPI_SteamUser_v023", "SteamAPI_SteamUser_v022", "SteamAPI_SteamUser_v021", "SteamAPI_SteamUser_v020", 0 }; if (!p) p = iface_ptr(n); return p; }
#define FLAT(ret, name, ...) ret (*name)(__VA_ARGS__) = steam_sym("SteamAPI_" #name)

/* registered guest callback objects */
static struct { uint32_t obj; int id; } cbs[32]; static int ncbs;
static int dispatch_on, dispatch_tried; static int32_t pipe_h;
static uint8_t pending_stats_received;   /* synthesize UserStatsReceived when the SDK has no RequestCurrentStats */

S(_SteamAPI_RegisterCallback){
    uint32_t obj = A(0); int id = (int)A(1); ST("RegisterCallback obj=%08x id=%d\n", obj, id);
    G[obj + 4] |= 1; st32(obj + 8, (uint32_t)id);                         /* m_nCallbackFlags |= registered; m_iCallback */
    for (int i = 0; i < ncbs; i++) if (cbs[i].obj == obj) { cbs[i].id = id; return; }
    if (ncbs < 32) { cbs[ncbs].obj = obj; cbs[ncbs].id = id; ncbs++; }
}
S(_SteamAPI_UnregisterCallback){
    uint32_t obj = A(0); ST("UnregisterCallback obj=%08x\n", obj); G[obj + 4] &= ~1;
    for (int i = 0; i < ncbs; i++) if (cbs[i].obj == obj) { cbs[i] = cbs[--ncbs]; break; }
}
static void deliver(CPU *c, int id, const void *data, uint32_t size){
    uint32_t g = 0;
    for (int i = 0; i < ncbs; i++) if (cbs[i].id == id) {
        if (!g) { g = gmalloc(size + 16); memset(G + g, 0, size + 16); memcpy(G + g, data, size); }
        uint32_t obj = cbs[i].obj, run = ld32(ld32(obj));                    /* vtable slot 0: Run(void *pvParam) */
        ST("callback %d -> guest object %08x\n", id, obj);
        uint32_t args[2] = { obj, g }; guest_invoke(c, run, 2, args);
    }
    if (g) gfree(g);
}
typedef struct { int32_t user; int id; uint8_t *param; int size; } HCallbackMsg;
S(_SteamAPI_RunCallbacks){
#ifdef STEAM_TEST_DOUBLE
    (void)c; return;
#else
    if (!dispatch_tried) {
        dispatch_tried = 1;
        void (*init)(void) = steam_sym("SteamAPI_ManualDispatch_Init"); int32_t (*getpipe)(void) = steam_sym("SteamAPI_GetHSteamPipe");
        if (init && getpipe) { init(); pipe_h = getpipe(); dispatch_on = 1; fprintf(stderr, "[steam] callbacks: manual dispatch on pipe %d\n", pipe_h); }
        else fprintf(stderr, "[steam] callbacks: this libsteam_api has no manual dispatch; stats callbacks will not reach the game\n");
    }
    if (!dispatch_on) { void (*f)(void) = steam_sym("SteamAPI_RunCallbacks"); if (f) f(); return; }
    if (pending_stats_received) {                                              /* UserStatsReceived_t {uint64 game; int result; uint64 user} */
        pending_stats_received = 0; uint8_t m[20] = {0}; uint64_t game = 0, uid = 0; int32_t ok = 1;
        FLAT(uint32_t, ISteamUtils_GetAppID, void*); if (ISteamUtils_GetAppID && utils()) game = ISteamUtils_GetAppID(utils());
        FLAT(uint64_t, ISteamUser_GetSteamID, void*); if (ISteamUser_GetSteamID && user()) uid = ISteamUser_GetSteamID(user());
        memcpy(m, &game, 8); memcpy(m + 8, &ok, 4); memcpy(m + 12, &uid, 8);
        fprintf(stderr, "[steam] stats are loaded by Steam itself (no RequestCurrentStats in this SDK): telling the game\n");
        deliver(c, 1101, m, 20);
    }
    void (*runframe)(int32_t) = steam_sym("SteamAPI_ManualDispatch_RunFrame");
    int (*next)(int32_t, HCallbackMsg*) = steam_sym("SteamAPI_ManualDispatch_GetNextCallback");
    void (*freelast)(int32_t) = steam_sym("SteamAPI_ManualDispatch_FreeLastCallback");
    if (!runframe || !next || !freelast) return;
    runframe(pipe_h);
    HCallbackMsg m;
    while (next(pipe_h, &m) & 0xff) {
        ST("callback id %d (%d bytes)\n", m.id, m.size);
        if (m.id == 1101 || m.id == 1102 || m.id == 1103 || m.id == 331) {
            if (m.id == 1102 || m.id == 1103) fprintf(stderr, "[steam] %s\n", m.id == 1102 ? "stats stored on Steam" : "achievement stored on Steam");
            uint8_t copy[512]; uint32_t n = m.size > 0 && m.size < 512 ? (uint32_t)m.size : 0; memcpy(copy, m.param, n);
            freelast(pipe_h); deliver(c, m.id, copy, n);
        } else freelast(pipe_h);
    }
#endif
}
S(_SteamAPI_Shutdown){ void (*f)(void) = steam_sym("SteamAPI_Shutdown"); if (f) f(); }

/* Interface objects: each vtable slot is a distinct host function that reports (interface, slot) to steam_method(). */
static void steam_method(CPU *c, int iface_id, int slot);
#define M1(I,N) static void sm_##I##_##N(CPU *c){ steam_method(c, I, N); }
#define M8(I,B) M1(I,B##0) M1(I,B##1) M1(I,B##2) M1(I,B##3) M1(I,B##4) M1(I,B##5) M1(I,B##6) M1(I,B##7)
#define MI(I) M8(I,1) M8(I,2) M8(I,3) M8(I,4) M8(I,5) M8(I,6) M8(I,7) M8(I,8)
MI(0) MI(1) MI(2)
#define R1(I,N) sm_##I##_##N,
#define R8(I,B) R1(I,B##0) R1(I,B##1) R1(I,B##2) R1(I,B##3) R1(I,B##4) R1(I,B##5) R1(I,B##6) R1(I,B##7)
#define RI(I) { R8(I,1) R8(I,2) R8(I,3) R8(I,4) R8(I,5) R8(I,6) R8(I,7) R8(I,8) }
static GuestFnPtr steam_slots[3][64] = { RI(0), RI(1), RI(2) };
static const char *const iface_name[3] = { "SteamClient", "SteamUserStats", "SteamUtils" };
static uint32_t iface(int id){
    uint32_t vt = gmalloc(64*4), obj = gmalloc(16);
    for (int i = 0; i < 64; i++) { char *n = malloc(40); snprintf(n, 40, "%s_slot%d", iface_name[id], i); st32(vt + 4*i, rt_synth(n, steam_slots[id][i])); }
    st32(obj, vt); return obj;
}
#define NAME (A(1) ? (const char *)GPTR(A(1)) : "")
static void user_stats_method(CPU *c, int slot){
    /* slot order of ISteamUserStats as the game's SDK declared it */
    void *us = user_stats(); uint32_t r = 0;
    switch (slot) {
    case 0: { FLAT(int, ISteamUserStats_RequestCurrentStats, void*);                                   /* RequestCurrentStats() */
              if (ISteamUserStats_RequestCurrentStats && us) r = ISteamUserStats_RequestCurrentStats(us) & 0xff;
              else if (us) { pending_stats_received = 1; r = 1; }
              ST("RequestCurrentStats -> %u\n", r); break; }
    case 1: { FLAT(int, ISteamUserStats_GetStatInt32, void*, const char*, int32_t*); int32_t v = 0;   /* GetStat(name, int32*) */
              if (ISteamUserStats_GetStatInt32 && us) r = ISteamUserStats_GetStatInt32(us, NAME, &v) & 0xff;
              if (r && A(2)) st32(A(2), (uint32_t)v); ST("GetStat %s -> %u (%d)\n", NAME, r, v); break; }
    case 2: { FLAT(int, ISteamUserStats_GetStatFloat, void*, const char*, float*); float v = 0;        /* GetStat(name, float*) */
              if (ISteamUserStats_GetStatFloat && us) r = ISteamUserStats_GetStatFloat(us, NAME, &v) & 0xff;
              if (r && A(2)) memcpy(G + A(2), &v, 4); ST("GetStat %s -> %u (%g)\n", NAME, r, v); break; }
    case 3: { FLAT(int, ISteamUserStats_SetStatInt32, void*, const char*, int32_t);                   /* SetStat(name, int32) */
              if (ISteamUserStats_SetStatInt32 && us) r = ISteamUserStats_SetStatInt32(us, NAME, (int32_t)A(2)) & 0xff;
              ST("SetStat %s = %d -> %u\n", NAME, (int32_t)A(2), r); break; }
    case 4: { FLAT(int, ISteamUserStats_SetStatFloat, void*, const char*, float);                     /* SetStat(name, float) */
              if (ISteamUserStats_SetStatFloat && us) r = ISteamUserStats_SetStatFloat(us, NAME, ARGF(c,2)) & 0xff;
              ST("SetStat %s = %g -> %u\n", NAME, ARGF(c,2), r); break; }
    case 5: { FLAT(int, ISteamUserStats_UpdateAvgRateStat, void*, const char*, float, double); double d; memcpy(&d, G + c->r[4] + 16, 8);
              if (ISteamUserStats_UpdateAvgRateStat && us) r = ISteamUserStats_UpdateAvgRateStat(us, NAME, ARGF(c,2), d) & 0xff; break; }
    case 6: { FLAT(int, ISteamUserStats_GetAchievement, void*, const char*, uint8_t*); uint8_t v = 0;   /* GetAchievement(name, bool*) */
              if (ISteamUserStats_GetAchievement && us) r = ISteamUserStats_GetAchievement(us, NAME, &v) & 0xff;
              if (r && A(2)) G[A(2)] = v; ST("GetAchievement %s -> %u (%u)\n", NAME, r, v); break; }
    case 7: { FLAT(int, ISteamUserStats_SetAchievement, void*, const char*);                           /* SetAchievement(name) */
              if (ISteamUserStats_SetAchievement && us) r = ISteamUserStats_SetAchievement(us, NAME) & 0xff;
              fprintf(stderr, "[steam] achievement unlocked: %s (%s)\n", NAME, r ? "ok" : "rejected by Steam"); break; }
    case 8: { FLAT(int, ISteamUserStats_ClearAchievement, void*, const char*);
              if (ISteamUserStats_ClearAchievement && us) r = ISteamUserStats_ClearAchievement(us, NAME) & 0xff; ST("ClearAchievement %s -> %u\n", NAME, r); break; }
    case 9: { FLAT(int, ISteamUserStats_GetAchievementAndUnlockTime, void*, const char*, uint8_t*, uint32_t*); uint8_t v = 0; uint32_t t = 0;
              if (ISteamUserStats_GetAchievementAndUnlockTime && us) r = ISteamUserStats_GetAchievementAndUnlockTime(us, NAME, &v, &t) & 0xff;
              if (r) { if (A(2)) G[A(2)] = v; if (A(3)) st32(A(3), t); } break; }
    case 10: { FLAT(int, ISteamUserStats_StoreStats, void*);                                           /* StoreStats() */
              if (ISteamUserStats_StoreStats && us) r = ISteamUserStats_StoreStats(us) & 0xff; ST("StoreStats -> %u\n", r); break; }
    case 11: { r = 0; break; }                                                                           /* GetAchievementIcon: no icon */
    case 12: { FLAT(const char *, ISteamUserStats_GetAchievementDisplayAttribute, void*, const char*, const char*);   /* name/desc text */
              const char *key = A(2) ? (const char *)GPTR(A(2)) : "", *v = ISteamUserStats_GetAchievementDisplayAttribute && us ? ISteamUserStats_GetAchievementDisplayAttribute(us, NAME, key) : 0;
              if (!v) v = "";
              static struct { char *k; uint32_t g; } cache[256]; static int nc; char kk[300]; snprintf(kk, sizeof kk, "%s\x01%s\x01%s", NAME, key, v);
              int i; for (i = 0; i < nc && strcmp(cache[i].k, kk); i++) ;
              if (i == nc) { if (nc == 256) { r = gstrdup_host(v); break; } cache[nc].k = strdup(kk); cache[nc].g = gstrdup_host(v); nc++; }
              r = cache[i].g; ST("GetAchievementDisplayAttribute %s %s -> %s\n", NAME, key, v); break; }
    case 13: { FLAT(int, ISteamUserStats_IndicateAchievementProgress, void*, const char*, uint32_t, uint32_t);
              if (ISteamUserStats_IndicateAchievementProgress && us) r = ISteamUserStats_IndicateAchievementProgress(us, NAME, A(2), A(3)) & 0xff; break; }
    default: fprintf(stderr, "[steam] SteamUserStats method %d not forwarded\n", slot);
    }
    RET32(c, r);
}
static void steam_method(CPU *c, int id, int slot0){
    int slot = (slot0 / 10 - 1) * 8 + slot0 % 10;   /* generated names 10..17,20..27,...,80..87 -> 0..63 */
#ifdef STEAM_TEST_DOUBLE
    ST("%s slot %d\n", iface_name[id], slot); RET32(c, 0); return;
#endif
    if (id == 1) { user_stats_method(c, slot); return; }
    if (id == 2 && slot == 9) { FLAT(uint32_t, ISteamUtils_GetAppID, void*); uint32_t r = ISteamUtils_GetAppID && utils() ? ISteamUtils_GetAppID(utils()) : 0; ST("GetAppID -> %u\n", r); RET32(c, r); return; }
    if (id == 2 && slot == 10) { FLAT(void, ISteamUtils_SetOverlayNotificationPosition, void*, int); if (ISteamUtils_SetOverlayNotificationPosition && utils()) ISteamUtils_SetOverlayNotificationPosition(utils(), (int)A(1)); RET32(c, 0); return; }
    if (id == 2 && slot == 23) { FLAT(int, ISteamUtils_IsOverlayEnabled, void*); RET32(c, ISteamUtils_IsOverlayEnabled && utils() ? ISteamUtils_IsOverlayEnabled(utils()) & 0xff : 0); return; }
    ST("%s slot %d ignored\n", iface_name[id], slot);   /* SteamClient slot 21 = SetWarningMessageHook */
    RET32(c, 0);
}
S(_SteamClient){ static uint32_t o; if(!o) o = iface(0); RET32(c, o); }
S(_SteamUserStats){ static uint32_t o; if(!o) o = iface(1); RET32(c, o); }
S(_SteamUtils){ static uint32_t o; if(!o) o = iface(2); RET32(c, o); }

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
