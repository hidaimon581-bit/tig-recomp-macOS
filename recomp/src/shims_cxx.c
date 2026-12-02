/* libstdc++ (GCC 4.2, i386 Darwin) ABI layer + Itanium C++ exception runtime for the recompiled guest.
 *
 * The guest is 32-bit; every object these shims touch lives in guest memory with the *original* class
 * layouts, because the game's own (lifted) code reads fields inline. Layouts used (offsets in bytes):
 *
 *   std::string (COW):   [_M_p] -> chars;  rep header 12 bytes before chars: {length, capacity, refcount}
 *   _Rb_tree_node_base:  {color(0=red,1=black), parent, left, right}
 *   _List_node_base:     {next, prev}
 *   ios_base (112 B):    vptr@0 precision@4 width@8 flags@12 exceptions@16 *state@20* callbacks@24
 *                        word_zero@28 local_words@36 word_size@100 word@104 locale@108
 *   basic_ios (136 B):   ios_base + tie@112 fill@116 fill_init@117 *streambuf@120* ctype@124 numput@128 numget@132
 *   basic_streambuf:     vptr@0 in_beg@4 in_cur@8 in_end@12 out_beg@16 out_cur@20 out_end@24 locale@28
 *   streambuf vtable:    [0]~D1 [1]~D0 [2]imbue [3]setbuf [4]seekoff [5]seekpos [6]sync [7]showmanyc
 *                        [8]xsgetn [9]underflow [10]uflow [11]pbackfail [12]xsputn [13]overflow
 *   vtable prefix:       vptr[-12]=virtual-base offset  vptr[-8]=offset-to-top  vptr[-4]=type_info*
 *   Darwin i386 ABI:     functions returning a struct take a hidden first pointer arg and pop it (ret 4).
 */
#define _GNU_SOURCE
#include "rt.h"
#include <stdio.h>
#include <stdlib.h>

#define S(name) void shim##name(CPU *c)
#define A(n) ARG32(c,n)
static int trace_exc = -1;
#define EOF_ (-1)
#define GOODBIT 0
#define BADBIT  1
#define EOFBIT  2
#define FAILBIT 4

static void die(const char *fmt, const char *a){ fprintf(stderr, fmt, a); fputc('\n', stderr); fflush(0); abort(); }

/* ================================================================== data symbols */
static uint32_t empty_rep;                 /* std::string::_Rep::_S_empty_rep_storage */
static uint32_t cout_addr, cerr_addr, locale_impl;
static uint32_t vt_class, vt_si, vt_vmi, vt_ptr;   /* sentinel vtables of the __cxxabiv1 type_info classes */

static uint32_t zblock(uint32_t n){ uint32_t p = gmalloc(n); memset(G + p, 0, n); return p; }
static uint32_t typeinfo_vt(uint32_t *slot){ if (!*slot) *slot = zblock(64); return *slot; }

uint32_t rt_data_symbol(const char *n){
    if (!strcmp(n, "__ZNSs4_Rep20_S_empty_rep_storageE")) return empty_rep = empty_rep ? empty_rep : zblock(64);
    if (!strcmp(n, "___stack_chk_guard")) { uint32_t p = gmalloc(4); st32(p, 0xa5c3e17bu); return p; }
    if (!strcmp(n, "___stderrp")) { uint32_t p = gmalloc(4); st32(p, 3); return p; }
    if (!strcmp(n, "___stdoutp")) { uint32_t p = gmalloc(4); st32(p, 2); return p; }
    if (!strcmp(n, "__ZSt4cout")) return cout_addr = zblock(512);
    if (!strcmp(n, "__ZSt4cerr")) return cerr_addr = zblock(512);
    if (!strcmp(n, "__ZTVN10__cxxabiv117__class_type_infoE"))    return typeinfo_vt(&vt_class);
    if (!strcmp(n, "__ZTVN10__cxxabiv120__si_class_type_infoE")) return typeinfo_vt(&vt_si);
    if (!strcmp(n, "__ZTVN10__cxxabiv121__vmi_class_type_infoE"))return typeinfo_vt(&vt_vmi);
    if (!strcmp(n, "__ZTVN10__cxxabiv119__pointer_type_infoE"))  return typeinfo_vt(&vt_ptr);
    if (!strncmp(n, "__ZTI", 5)) {                   /* typeinfo of a library type: {vptr, name} */
        uint32_t t = zblock(16); st32(t, typeinfo_vt(&vt_class) + 8); st32(t + 4, gstrdup_host(n + 4)); return t;
    }
    return 0;
}

/* ================================================================== type_info + matching */
static int ti_kind(uint32_t ti){ uint32_t v = ld32(ti) - 8; return v == vt_class ? 1 : v == vt_si ? 2 : v == vt_vmi ? 3 : v == vt_ptr ? 4 : 0; }
static const char *ti_name(uint32_t ti){ const char *s = GPTR(ld32(ti + 4)); return *s == '*' ? s + 1 : s; }
static int ti_same(uint32_t a, uint32_t b){ return a == b || !strcmp(ti_name(a), ti_name(b)); }

/* is `target` ti (or a base of it)? accumulates the non-virtual base offset */
static int find_base(uint32_t ti, uint32_t target, int32_t *off){
    if (ti_same(ti, target)) return 1;
    switch (ti_kind(ti)) {
    case 2: return find_base(ld32(ti + 8), target, off);
    case 3: {
        uint32_t n = ld32(ti + 12);
        for (uint32_t i = 0; i < n; i++) {
            uint32_t base = ld32(ti + 16 + 8 * i), of = ld32(ti + 20 + 8 * i);
            int32_t o2 = *off + (((of & 1) == 0) ? ((int32_t)of >> 8) : 0);   /* virtual bases: offset 0 (unsupported) */
            if (find_base(base, target, &o2)) { *off = o2; return 1; }
        }
        return 0; }
    }
    return 0;
}

/* may an exception of type `thrown` (object at obj) be caught by a handler for `catch_ti`? */
static int do_catch(uint32_t thrown, uint32_t catch_ti, uint32_t obj, uint32_t *adj){
    int tk = ti_kind(thrown), ck = ti_kind(catch_ti);
    if (tk == 4) {                                   /* thrown a pointer: the exception object is the pointer */
        if (ck != 4) return 0;
        uint32_t ptr = ld32(obj), tp = ld32(thrown + 12), cp = ld32(catch_ti + 12);
        if (!strcmp(ti_name(cp), "v")) { *adj = ptr; return 1; }                /* catch (void*) */
        int32_t off = 0;
        if (find_base(tp, cp, &off)) { *adj = ptr ? ptr + off : 0; return 1; }
        return 0;
    }
    if (ck == 4 || ck == 0) return 0;
    int32_t off = 0;
    if (find_base(thrown, catch_ti, &off)) { *adj = obj + off; return 1; }
    return 0;
}

/* ================================================================== exception runtime */
/* header placed before the thrown object: +0 type_info +4 dtor +8 handlerCount +12 next +16 adjustedPtr */
#define HDR 48
#define H_TYPE(h) ld32((h))
#define H_DTOR(h) ld32((h) + 4)

/* Called by lifted code after a call returned with c->unwind set, at a call site that has a landing pad.
   Walks the call site's action chain; on a match, resumes the pad with eax=exception, edx=selector. */
int unwind_land(CPU *c, const int32_t *p){
    if (trace_exc > 0) fprintf(stderr, "[unwind] landing-pad search at call site, chain %p\n", (const void*)p);
    uint32_t h = c->exc, obj = h + HDR, tti = H_TYPE(h);
    while (*p != 0x7fffffff) {
        int32_t sel = p[0], kind = p[1], n = p[2]; const int32_t *ts = p + 3; p += 3 + 2 * n;
        uint32_t adj = obj; int ok = 0;
        switch (kind) {
        case 0: ok = 1; break;                                                    /* cleanup */
        case 2: ok = 1; break;                                                    /* catch (...) */
        case 1: ok = do_catch(tti, ts[1] ? ld32(ts[0]) : (uint32_t)ts[0], obj, &adj); break;
        case 3: { int allowed = 0;                                                 /* throw() specification */
            for (int i = 0; i < n; i++) { uint32_t u; if (do_catch(tti, ts[2*i+1] ? ld32(ts[2*i]) : (uint32_t)ts[2*i], obj, &u)) allowed = 1; }
            ok = !allowed; break; }
        }
        if (ok) { st32(h + 16, adj); c->unwind = 0; c->r[0] = h; c->r[2] = (uint32_t)(kind == 0 ? 0 : sel); return 1; }
    }
    return 0;
}

static void destroy_exception(CPU *c, uint32_t h){
    uint32_t d = H_DTOR(h), obj = h + HDR;
    if (d) { uint32_t a[1] = { obj }; int u = c->unwind; c->unwind = 0; guest_invoke(c, d, 1, a); c->unwind = u; }
    gfree(h);
}
S(___cxa_allocate_exception){ uint32_t h = gmalloc(HDR + A(0)); memset(G + h, 0, HDR); RET32(c, h + HDR); }
S(___cxa_free_exception){ gfree(A(0) - HDR); }
S(___cxa_throw){ if (trace_exc < 0) trace_exc = getenv("TIG_TRACE_EXC") != 0;
    if (trace_exc) { uint32_t t = A(1); fprintf(stderr, "[throw] type=%s (kind %d) obj=0x%x\n", ti_name(t), ti_kind(t), A(0)); }
    uint32_t h = A(0) - HDR; st32(h, A(1)); st32(h + 4, A(2)); st32(h + 8, 0); st32(h + 16, A(0)); c->exc = h; c->unwind = 1; }
S(___cxa_begin_catch){
    uint32_t h = A(0); int32_t hc = (int32_t)ld32(h + 8);
    if (hc == 0) { st32(h + 12, c->caught); c->caught = h; hc = 1; } else if (hc < 0) hc = -hc + 1; else hc++;
    st32(h + 8, (uint32_t)hc); RET32(c, ld32(h + 16));
}
S(___cxa_end_catch){
    uint32_t h = c->caught; if (!h) return; int32_t hc = (int32_t)ld32(h + 8);
    if (hc < 0) { if (++hc == 0) c->caught = ld32(h + 12); st32(h + 8, (uint32_t)hc); }
    else if (--hc == 0) { c->caught = ld32(h + 12); destroy_exception(c, h); }
    else st32(h + 8, (uint32_t)hc);
}
S(___cxa_rethrow){ uint32_t h = c->caught; if (!h) die("rethrow with no active exception%s", ""); st32(h + 8, (uint32_t)(-(int32_t)ld32(h + 8))); c->exc = h; c->unwind = 1; }
S(___cxa_get_exception_ptr){ RET32(c, ld32(A(0) + 16)); }
S(__Unwind_Resume){ c->exc = A(0); c->unwind = 1; }
S(___cxa_call_unexpected){ uint32_t h = A(0); die("guest: exception of type %s escaped a function with a throw() specification (std::unexpected)", h ? ti_name(H_TYPE(h)) : "?"); }
S(__ZSt9terminatev){ die("guest called std::terminate()%s", ""); }
S(___cxa_pure_virtual){ die("guest: pure virtual function called%s", ""); }
S(__ZSt17__throw_bad_allocv){ die("guest: std::bad_alloc%s", ""); }
S(__ZSt20__throw_length_errorPKc){ die("guest: std::length_error: %s", GPTR(A(0))); }

S(___dynamic_cast){
    uint32_t src = A(0), dst = A(2); if (!src) { RET32(c, 0); return; }
    uint32_t vptr = ld32(src), most = src + ld32(vptr - 8), dyn = ld32(vptr - 4); int32_t off = 0;
    RET32(c, find_base(dyn, dst, &off) ? most + off : 0);
}

/* ================================================================== std::string (COW, GCC 4.2) */
#define EMPTYP (empty_rep + 12)
static uint32_t rep_new(uint32_t cap){ uint32_t r = gmalloc(12 + cap + 1); st32(r, 0); st32(r + 4, cap); st32(r + 8, 0); return r; }
static void rep_dispose(uint32_t r){
    if (r == empty_rep) return;
    int32_t old = __atomic_fetch_add((int32_t *)(G + r + 8), -1, __ATOMIC_ACQ_REL);
    if (old <= 0) gfree(r);
}
static void str_init(uint32_t self, const char *s, uint32_t n){
    if (!n) { st32(self, EMPTYP); return; }
    uint32_t r = rep_new(n); memcpy(G + r + 12, s, n); st32(r, n); G[r + 12 + n] = 0; st32(self, r + 12);
}
static void str_append(uint32_t self, const char *s, uint32_t n){
    if (!n) return;
    uint32_t p = ld32(self), r = p - 12, len = ld32(r), cap = ld32(r + 4); int32_t rc = (int32_t)ld32(r + 8);
    uint32_t nl = len + n; char *tmp = 0;
    if ((uint8_t *)s >= G + r && (uint8_t *)s < G + r + 13 + cap) { tmp = malloc(n); memcpy(tmp, s, n); s = tmp; }
    if (r == empty_rep || nl > cap || rc > 0) {
        uint32_t nc = nl > 2 * cap ? nl : 2 * cap; if (nc < 15) nc = 15;
        uint32_t nr = rep_new(nc); memcpy(G + nr + 12, G + p, len); st32(nr, len);
        rep_dispose(r); r = nr; p = nr + 12; st32(self, p);
    }
    memcpy(G + p + len, s, n); st32(r, nl); G[p + nl] = 0; free(tmp);
}
S(__ZNSsC1EPKcRKSaIcE){ uint32_t self = A(0); str_init(self, GPTR(A(1)), (uint32_t)strlen(GPTR(A(1)))); RET32(c, self); }
S(__ZNSsC1ERKSs){
    uint32_t self = A(0), other = ld32(A(1)), r = other - 12;
    if (r == empty_rep) st32(self, other);
    else if ((int32_t)ld32(r + 8) < 0) str_init(self, GPTR(other), ld32(r));        /* leaked rep: must copy */
    else { __atomic_fetch_add((int32_t *)(G + r + 8), 1, __ATOMIC_ACQ_REL); st32(self, other); }
    RET32(c, self);
}
S(__ZNSsD2Ev){ rep_dispose(ld32(A(0)) - 12); }
S(__ZNSs4_Rep10_M_destroyERKSaIcE){ gfree(A(0)); }
S(__ZNSs6appendEPKcm){ str_append(A(0), GPTR(A(1)), A(2)); RET32(c, A(0)); }
S(__ZNSs6appendERKSs){ uint32_t o = ld32(A(1)); str_append(A(0), GPTR(o), ld32(o - 12)); RET32(c, A(0)); }

/* ================================================================== red-black tree helpers (tree.cc) */
#define COL(n)  ld32(n)
#define PAR(n)  ld32((n) + 4)
#define LFT(n)  ld32((n) + 8)
#define RGT(n)  ld32((n) + 12)
#define SCOL(n,v) st32((n), (v))
#define SPAR(n,v) st32((n) + 4, (v))
#define SLFT(n,v) st32((n) + 8, (v))
#define SRGT(n,v) st32((n) + 12, (v))
#define RED 0
#define BLACK 1
#define ROOT(h)  PAR(h)
#define SROOT(h,v) SPAR((h), (v))

static uint32_t rb_inc(uint32_t x){
    if (RGT(x)) { x = RGT(x); while (LFT(x)) x = LFT(x); }
    else { uint32_t y = PAR(x); while (x == RGT(y)) { x = y; y = PAR(y); } if (RGT(x) != y) x = y; }
    return x;
}
static uint32_t rb_dec(uint32_t x){
    if (COL(x) == RED && PAR(PAR(x)) == x) x = RGT(x);
    else if (LFT(x)) { uint32_t y = LFT(x); while (RGT(y)) y = RGT(y); x = y; }
    else { uint32_t y = PAR(x); while (x == LFT(y)) { x = y; y = PAR(y); } x = y; }
    return x;
}
static void rot_left(uint32_t x, uint32_t h){
    uint32_t y = RGT(x); SRGT(x, LFT(y)); if (LFT(y)) SPAR(LFT(y), x);
    SPAR(y, PAR(x));
    if (x == ROOT(h)) SROOT(h, y); else if (x == LFT(PAR(x))) SLFT(PAR(x), y); else SRGT(PAR(x), y);
    SLFT(y, x); SPAR(x, y);
}
static void rot_right(uint32_t x, uint32_t h){
    uint32_t y = LFT(x); SLFT(x, RGT(y)); if (RGT(y)) SPAR(RGT(y), x);
    SPAR(y, PAR(x));
    if (x == ROOT(h)) SROOT(h, y); else if (x == RGT(PAR(x))) SRGT(PAR(x), y); else SLFT(PAR(x), y);
    SRGT(y, x); SPAR(x, y);
}
static void rb_insert(int left, uint32_t x, uint32_t p, uint32_t h){
    SPAR(x, p); SLFT(x, 0); SRGT(x, 0); SCOL(x, RED);
    if (left) { SLFT(p, x); if (p == h) { SROOT(h, x); SRGT(h, x); } else if (p == LFT(h)) SLFT(h, x); }
    else { SRGT(p, x); if (p == RGT(h)) SRGT(h, x); }
    while (x != ROOT(h) && COL(PAR(x)) == RED) {
        uint32_t xpp = PAR(PAR(x));
        if (PAR(x) == LFT(xpp)) {
            uint32_t y = RGT(xpp);
            if (y && COL(y) == RED) { SCOL(PAR(x), BLACK); SCOL(y, BLACK); SCOL(xpp, RED); x = xpp; }
            else { if (x == RGT(PAR(x))) { x = PAR(x); rot_left(x, h); }
                   SCOL(PAR(x), BLACK); SCOL(PAR(PAR(x)), RED); rot_right(PAR(PAR(x)), h); }
        } else {
            uint32_t y = LFT(xpp);
            if (y && COL(y) == RED) { SCOL(PAR(x), BLACK); SCOL(y, BLACK); SCOL(xpp, RED); x = xpp; }
            else { if (x == LFT(PAR(x))) { x = PAR(x); rot_right(x, h); }
                   SCOL(PAR(x), BLACK); SCOL(PAR(PAR(x)), RED); rot_left(PAR(PAR(x)), h); }
        }
    }
    SCOL(ROOT(h), BLACK);
}
static uint32_t rb_erase(uint32_t z, uint32_t h){
    uint32_t y = z, x = 0, xp = 0;
    if (!LFT(y)) x = RGT(y); else if (!RGT(y)) x = LFT(y);
    else { y = RGT(y); while (LFT(y)) y = LFT(y); x = RGT(y); }
    if (y != z) {
        SPAR(LFT(z), y); SLFT(y, LFT(z));
        if (y != RGT(z)) { xp = PAR(y); if (x) SPAR(x, PAR(y)); SLFT(PAR(y), x); SRGT(y, RGT(z)); SPAR(RGT(z), y); }
        else xp = y;
        if (ROOT(h) == z) SROOT(h, y); else if (LFT(PAR(z)) == z) SLFT(PAR(z), y); else SRGT(PAR(z), y);
        SPAR(y, PAR(z));
        uint32_t t = COL(y); SCOL(y, COL(z)); SCOL(z, t); y = z;
    } else {
        xp = PAR(y); if (x) SPAR(x, PAR(y));
        if (ROOT(h) == z) SROOT(h, x); else if (LFT(PAR(z)) == z) SLFT(PAR(z), x); else SRGT(PAR(z), x);
        if (LFT(h) == z) { if (!RGT(z)) SLFT(h, PAR(z)); else { uint32_t m = x; while (LFT(m)) m = LFT(m); SLFT(h, m); } }
        if (RGT(h) == z) { if (!LFT(z)) SRGT(h, PAR(z)); else { uint32_t m = x; while (RGT(m)) m = RGT(m); SRGT(h, m); } }
    }
    if (COL(y) != RED) {
        while (x != ROOT(h) && (x == 0 || COL(x) == BLACK)) {
            if (x == LFT(xp)) {
                uint32_t w = RGT(xp);
                if (COL(w) == RED) { SCOL(w, BLACK); SCOL(xp, RED); rot_left(xp, h); w = RGT(xp); }
                if ((!LFT(w) || COL(LFT(w)) == BLACK) && (!RGT(w) || COL(RGT(w)) == BLACK)) { SCOL(w, RED); x = xp; xp = PAR(xp); }
                else {
                    if (!RGT(w) || COL(RGT(w)) == BLACK) { SCOL(LFT(w), BLACK); SCOL(w, RED); rot_right(w, h); w = RGT(xp); }
                    SCOL(w, COL(xp)); SCOL(xp, BLACK); if (RGT(w)) SCOL(RGT(w), BLACK); rot_left(xp, h); break;
                }
            } else {
                uint32_t w = LFT(xp);
                if (COL(w) == RED) { SCOL(w, BLACK); SCOL(xp, RED); rot_right(xp, h); w = LFT(xp); }
                if ((!RGT(w) || COL(RGT(w)) == BLACK) && (!LFT(w) || COL(LFT(w)) == BLACK)) { SCOL(w, RED); x = xp; xp = PAR(xp); }
                else {
                    if (!LFT(w) || COL(LFT(w)) == BLACK) { SCOL(RGT(w), BLACK); SCOL(w, RED); rot_left(w, h); w = LFT(xp); }
                    SCOL(w, COL(xp)); SCOL(xp, BLACK); if (LFT(w)) SCOL(LFT(w), BLACK); rot_right(xp, h); break;
                }
            }
        }
        if (x) SCOL(x, BLACK);
    }
    return y;
}
S(__ZSt18_Rb_tree_incrementPSt18_Rb_tree_node_base){ RET32(c, rb_inc(A(0))); }
S(__ZSt18_Rb_tree_incrementPKSt18_Rb_tree_node_base){ RET32(c, rb_inc(A(0))); }
S(__ZSt18_Rb_tree_decrementPSt18_Rb_tree_node_base){ RET32(c, rb_dec(A(0))); }
S(__ZSt18_Rb_tree_decrementPKSt18_Rb_tree_node_base){ RET32(c, rb_dec(A(0))); }
S(__ZSt29_Rb_tree_insert_and_rebalancebPSt18_Rb_tree_node_baseS0_RS_){ rb_insert((int)(A(0) & 0xff), A(1), A(2), A(3)); }
S(__ZSt28_Rb_tree_rebalance_for_erasePSt18_Rb_tree_node_baseRS_){ RET32(c, rb_erase(A(0), A(1))); }

/* ================================================================== std::list node base */
S(__ZNSt15_List_node_base4hookEPS_){ uint32_t n = A(0), pos = A(1); st32(n, pos); st32(n + 4, ld32(pos + 4)); st32(ld32(pos + 4), n); st32(pos + 4, n); }
S(__ZNSt15_List_node_base6unhookEv){ uint32_t n = A(0), nx = ld32(n), pv = ld32(n + 4); st32(pv, nx); st32(nx + 4, pv); }

/* ================================================================== locale / ios_base / basic_ios */
static uint32_t the_locale(void){ if (!locale_impl) locale_impl = zblock(64); return locale_impl; }
S(__ZNSt6localeC1Ev){ st32(A(0), the_locale()); }
S(__ZNSt6localeD1Ev){ }
S(__ZNSt8ios_base4InitC1Ev){ }
S(__ZNSt8ios_base4InitD1Ev){ }
static void ios_base_ctor(uint32_t io){
    memset(G + io + 4, 0, 108); st32(io + 100, 8); st32(io + 104, io + 36); st32(io + 108, the_locale());
}
S(__ZNSt8ios_baseC2Ev){ ios_base_ctor(A(0)); }
S(__ZNSt8ios_baseD2Ev){ }
static void basic_ios_init(uint32_t io, uint32_t sb){
    st32(io + 4, 6); st32(io + 8, 0); st32(io + 12, 0x1002 /* skipws|dec */); st32(io + 16, 0);
    st32(io + 108, the_locale()); st32(io + 112, 0); st32(io + 116, 0); G[io + 117] = 0;
    st32(io + 120, sb); st32(io + 20, sb ? GOODBIT : BADBIT);
}
S(__ZNSt9basic_iosIcSt11char_traitsIcEE4initEPSt15basic_streambufIcS1_E){ basic_ios_init(A(0), A(1)); }
S(__ZNSt9basic_iosIcSt11char_traitsIcEE5clearESt12_Ios_Iostate){ uint32_t io = A(0), s = A(1); st32(io + 20, ld32(io + 120) ? s : (s | BADBIT)); }
S(__ZNSt9exceptionD2Ev){ }
S(__ZSt16__ostream_insertIcSt11char_traitsIcEERSt13basic_ostreamIT_T0_ES6_PKS3_i){
    FILE *f = A(0) == cerr_addr ? stderr : stdout; fwrite(GPTR(A(1)), 1, A(2), f); RET32(c, A(0));
}

/* ================================================================== streambuf default virtuals */
static uint32_t vcall(CPU *c, uint32_t obj, int slot, int n, const uint32_t *args){
    uint32_t a[8]; a[0] = obj; for (int i = 0; i < n; i++) a[i + 1] = args[i];
    return guest_invoke(c, ld32(ld32(obj) + 4 * slot), n + 1, a);
}
S(__ZNSt15basic_streambufIcSt11char_traitsIcEE4syncEv){ RET32(c, 0); }
S(__ZNSt15basic_streambufIcSt11char_traitsIcEE5imbueERKSt6locale){ }
S(__ZNSt15basic_streambufIcSt11char_traitsIcEE6setbufEPci){ RET32(c, A(0)); }
S(__ZNSt15basic_streambufIcSt11char_traitsIcEE9showmanycEv){ RET32(c, 0); }
S(__ZNSt15basic_streambufIcSt11char_traitsIcEE9pbackfailEi){ RET32(c, EOF_); }
S(__ZNSt15basic_streambufIcSt11char_traitsIcEE8overflowEi){ RET32(c, EOF_); }
S(__ZNSt15basic_streambufIcSt11char_traitsIcEE5uflowEv){
    uint32_t sb = A(0);
    if ((int32_t)vcall(c, sb, 9, 0, 0) == EOF_) { RET32(c, EOF_); return; }
    uint32_t cur = ld32(sb + 8); uint8_t ch = G[cur]; st32(sb + 8, cur + 1); RET32(c, ch);
}
S(__ZNSt15basic_streambufIcSt11char_traitsIcEE6xsgetnEPci){
    uint32_t sb = A(0), s = A(1); int32_t n = (int32_t)A(2), ret = 0;
    while (ret < n) {
        int32_t avail = (int32_t)(ld32(sb + 12) - ld32(sb + 8));
        if (avail > 0) { int32_t len = avail < n - ret ? avail : n - ret; memcpy(G + s, G + ld32(sb + 8), len); st32(sb + 8, ld32(sb + 8) + len); ret += len; s += len; }
        if (ret < n) { int32_t ch = (int32_t)vcall(c, sb, 10, 0, 0); if (ch == EOF_) break; G[s++] = (uint8_t)ch; ret++; }
    }
    RET32(c, ret);
}
S(__ZNSt15basic_streambufIcSt11char_traitsIcEE6xsputnEPKci){
    uint32_t sb = A(0), s = A(1); int32_t n = (int32_t)A(2), ret = 0;
    while (ret < n) {
        int32_t avail = (int32_t)(ld32(sb + 24) - ld32(sb + 20));
        if (avail > 0) { int32_t len = avail < n - ret ? avail : n - ret; memcpy(G + ld32(sb + 20), G + s, len); st32(sb + 20, ld32(sb + 20) + len); ret += len; s += len; }
        else { uint32_t a[1] = { G[s] }; if ((int32_t)vcall(c, sb, 13, 1, a) == EOF_) break; s++; ret++; }
    }
    RET32(c, ret);
}

/* ================================================================== std::istream (unformatted input) */
#define IOS(is)    ((is) + ld32(ld32(is) - 12))
#define STATE(io)  ld32((io) + 20)
#define SETSTATE(io, f) st32((io) + 20, STATE(io) | (f))
S(__ZNSiD0Ev){ RET32(c, A(0)); }
S(__ZNSiD1Ev){ RET32(c, A(0)); }
S(__ZTv0_n12_NSiD0Ev){ RET32(c, A(0)); }
S(__ZTv0_n12_NSiD1Ev){ RET32(c, A(0)); }

S(__ZNSi4readEPci){
    uint32_t is = A(0), io = IOS(is); st32(is + 4, 0);
    if (STATE(io)) { SETSTATE(io, FAILBIT); RET32(c, is); return; }
    uint32_t a[2] = { A(1), A(2) };
    uint32_t r = vcall(c, ld32(io + 120), 8, 2, a); st32(is + 4, r);
    if (r != A(2)) SETSTATE(io, EOFBIT | FAILBIT);
    RET32(c, is);
}
S(__ZNSi6ignoreEi){
    uint32_t is = A(0), io = IOS(is); int32_t n = (int32_t)A(1), cnt = 0; st32(is + 4, 0);
    if (STATE(io)) { SETSTATE(io, FAILBIT); RET32(c, is); return; }
    uint32_t sb = ld32(io + 120);
    while (cnt < n) {
        int32_t ch;
        if (ld32(sb + 8) < ld32(sb + 12)) { st32(sb + 8, ld32(sb + 8) + 1); ch = 0; } else ch = (int32_t)vcall(c, sb, 10, 0, 0);
        if (ch == EOF_) { SETSTATE(io, EOFBIT); break; }
        cnt++;
    }
    st32(is + 4, cnt); RET32(c, is);
}
S(__ZNSi5seekgExSt12_Ios_Seekdir){
    uint32_t is = A(0), io = IOS(is);
    if (!(STATE(io) & (FAILBIT | BADBIT))) {
        uint32_t sb = ld32(io + 120), tmp = zblock(136);
        uint32_t a[6] = { tmp, sb, A(1), A(2), A(3), 8 };
        guest_invoke(c, ld32(ld32(sb) + 16), 6, a);
        if (ld32(tmp) == 0xffffffffu && ld32(tmp + 4) == 0xffffffffu) SETSTATE(io, FAILBIT);
        gfree(tmp);
    }
    RET32(c, is);
}
S(__ZNSi5seekgESt4fposI11__mbstate_tE){
    uint32_t is = A(0), io = IOS(is);
    if (!(STATE(io) & (FAILBIT | BADBIT))) {
        uint32_t sb = ld32(io + 120), tmp = zblock(136), a[37]; int k = 0;
        a[k++] = tmp; a[k++] = sb; for (int i = 0; i < 34; i++) a[k++] = ld32(c->r[4] + 8 + 4 * i); a[k++] = 8;
        guest_invoke(c, ld32(ld32(sb) + 20), k, a);
        if (ld32(tmp) == 0xffffffffu && ld32(tmp + 4) == 0xffffffffu) SETSTATE(io, FAILBIT);
        gfree(tmp);
    }
    RET32(c, is);
}
S(__ZNSi5tellgEv){
    uint32_t sret = A(0), is = A(1), io = IOS(is);
    memset(G + sret, 0, 136);
    if (STATE(io) & (FAILBIT | BADBIT)) { st32(sret, 0xffffffffu); st32(sret + 4, 0xffffffffu); }
    else { uint32_t sb = ld32(io + 120), a[6] = { sret, sb, 0, 0, 1, 8 }; guest_invoke(c, ld32(ld32(sb) + 16), 6, a); }
    RET32(c, sret); c->r[4] += 4;                 /* callee pops the hidden struct-return pointer */
}

/* ================================================================== std::ifstream (host FILE* backed) */
/* object layout we choose: vptr@0 gcount@4 filebuf@8(+0x00 vptr, in/out ptrs, locale@40, FILE token@44) ios@0x80 */
#define IFS_IOS 0x80
static uint32_t fb_vt, ifs_vt, basic_ios_vt;
static void noop_shim(CPU *c){ (void)c; }
extern void rt_fclose(uint32_t tok);
static void fb_seekoff(CPU *c){           /* (sret, this, off_lo, off_hi, dir, mode) */
    uint32_t sret = A(0), sb = A(1); FILE *f = rt_file(ld32(sb + 44));
    int64_t off = (int64_t)(((uint64_t)A(3) << 32) | A(2)); int dir = (int)A(4);
    int64_t r = -1;
    if (f && fseeko(f, off, dir == 0 ? SEEK_SET : dir == 1 ? SEEK_CUR : SEEK_END) == 0) r = ftello(f);
    memset(G + sret, 0, 136); st32(sret, (uint32_t)r); st32(sret + 4, (uint32_t)((uint64_t)r >> 32));
    RET32(c, sret); c->r[4] += 4;
}
static void fb_seekpos(CPU *c){           /* (sret, this, pos[34 words], mode) */
    uint32_t sret = A(0), sb = A(1); FILE *f = rt_file(ld32(sb + 44));
    int64_t off = (int64_t)(((uint64_t)A(3) << 32) | A(2)), r = -1;
    if (f && fseeko(f, off, SEEK_SET) == 0) r = ftello(f);
    memset(G + sret, 0, 136); st32(sret, (uint32_t)r); st32(sret + 4, (uint32_t)((uint64_t)r >> 32));
    RET32(c, sret); c->r[4] += 4;
}
static void fb_xsgetn(CPU *c){ FILE *f = rt_file(ld32(A(0) + 44)); RET32(c, f ? (uint32_t)fread(GPTR(A(1)), 1, A(2), f) : 0); }
static void fb_underflow(CPU *c){ FILE *f = rt_file(ld32(A(0) + 44)); int ch = f ? fgetc(f) : -1; if (ch != -1) ungetc(ch, f); RET32(c, ch); }
static void fb_uflow(CPU *c){ FILE *f = rt_file(ld32(A(0) + 44)); RET32(c, f ? fgetc(f) : -1); }
static void fb_ret0(CPU *c){ RET32(c, 0); }
static void fb_eof(CPU *c){ RET32(c, EOF_); }
static void make_vtables(void){
    if (fb_vt) return;
    uint32_t base = zblock(16 + 14 * 4); fb_vt = base + 8;
    uint32_t sl[14] = { rt_synth("fb_dtor1", noop_shim), rt_synth("fb_dtor0", noop_shim), rt_synth("fb_imbue", noop_shim),
        rt_synth("fb_setbuf", fb_ret0), rt_synth("fb_seekoff", fb_seekoff), rt_synth("fb_seekpos", fb_seekpos),
        rt_synth("fb_sync", fb_ret0), rt_synth("fb_showmanyc", fb_ret0), rt_synth("fb_xsgetn", fb_xsgetn),
        rt_synth("fb_underflow", fb_underflow), rt_synth("fb_uflow", fb_uflow), rt_synth("fb_pbackfail", fb_eof),
        rt_synth("fb_xsputn", fb_ret0), rt_synth("fb_overflow", fb_eof) };
    for (int i = 0; i < 14; i++) st32(fb_vt + 4 * i, sl[i]);
    uint32_t b2 = zblock(16 + 8); ifs_vt = b2 + 16; st32(ifs_vt - 12, IFS_IOS);   /* vbase offset */
    st32(ifs_vt, rt_synth("ifs_dtor1", noop_shim)); st32(ifs_vt + 4, rt_synth("ifs_dtor0", noop_shim));
    uint32_t b3 = zblock(16 + 8); basic_ios_vt = b3 + 8;
    st32(basic_ios_vt, rt_synth("bios_dtor1", noop_shim)); st32(basic_ios_vt + 4, rt_synth("bios_dtor0", noop_shim));
}
S(__ZNSt14basic_ifstreamIcSt11char_traitsIcEEC1EPKcSt13_Ios_Openmode){
    make_vtables();
    uint32_t is = A(0), fb = is + 8, io = is + IFS_IOS;
    memset(G + is, 0, IFS_IOS + 136);
    st32(is, ifs_vt); st32(fb, fb_vt); st32(fb + 40, the_locale());
    ios_base_ctor(io); st32(io, basic_ios_vt); basic_ios_init(io, fb);
    FILE *f = fopen(GPTR(A(1)), "rb");
    if (trace_exc > 0) fprintf(stderr, "[ifstream] open %s -> %s\n", GPTR(A(1)), f ? "ok" : "FAILED");
    if (!f) SETSTATE(io, FAILBIT); else st32(fb + 44, rt_ftok(f));
}
S(__ZNSt14basic_ifstreamIcSt11char_traitsIcEE5closeEv){
    uint32_t is = A(0), fb = is + 8, io = is + IFS_IOS, tok = ld32(fb + 44);
    if (tok) { rt_fclose(tok); st32(fb + 44, 0); } else SETSTATE(io, FAILBIT);
}
S(__ZNSt14basic_ifstreamIcSt11char_traitsIcEED2Ev){ uint32_t tok = ld32(A(0) + 8 + 44); if (tok) { rt_fclose(tok); st32(A(0) + 8 + 44, 0); } }
