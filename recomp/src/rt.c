/* tig-recomp runtime: Mach-O (i386) loader, dispatcher, import stubs, guest heap */
#define _GNU_SOURCE
#include "guest.h"
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <pthread.h>
#include "rt.h"

uint8_t *G;
static pthread_mutex_t big = PTHREAD_MUTEX_INITIALIZER;
void guest_lock(void)   { pthread_mutex_lock(&big); }
void guest_unlock(void) { pthread_mutex_unlock(&big); }

/* ------------------------------------------------------------ guest heap (size-class free lists) */
#define HEAP_BASE 0x10000000u
#define HEAP_END  0x60000000u
static uint32_t heap_top = HEAP_BASE;
static uint32_t freelist[32];
static pthread_mutex_t heap_mu = PTHREAD_MUTEX_INITIALIZER;
static int cls(uint32_t n){ int k=4; while((1u<<k)<n+16) k++; return k; }
uint32_t gmalloc(uint32_t n){
    pthread_mutex_lock(&heap_mu);
    int k = cls(n?n:1); uint32_t p;
    if (freelist[k]) { p = freelist[k]; freelist[k] = ld32(p); }
    else { p = heap_top + 16; heap_top += 1u<<k; if (heap_top > HEAP_END) { fprintf(stderr,"guest heap exhausted\n"); abort(); } }
    st32(p-16, k); st32(p-12, n);
    pthread_mutex_unlock(&heap_mu);
    return p;
}
void gfree(uint32_t p){ if(!p) return; pthread_mutex_lock(&heap_mu); int k=ld32(p-16); st32(p,freelist[k]); freelist[k]=p; pthread_mutex_unlock(&heap_mu); }
uint32_t gsize(uint32_t p){ return p ? ld32(p-12) : 0; }
uint32_t grealloc(uint32_t p, uint32_t n){
    if(!p) return gmalloc(n); uint32_t o=gsize(p); if(n<=o && cls(n)==(int)ld32(p-16)) { st32(p-12,n); return p; }
    uint32_t q=gmalloc(n); memcpy(G+q,G+p,o<n?o:n); gfree(p); return q;
}
uint32_t gstrdup_host(const char *s){ uint32_t n=strlen(s)+1,p=gmalloc(n); memcpy(G+p,s,n); return p; }

/* ------------------------------------------------------------ Mach-O loader */
typedef struct { const char *name; } Unused;
static int load_macho(const char *path, uint32_t *entry_off, uint32_t *text_vm) {
    FILE *f = fopen(path, "rb"); if (!f) { perror(path); return -1; }
    fseek(f,0,SEEK_END); long n=ftell(f); fseek(f,0,SEEK_SET);
    uint8_t *d = malloc(n); if (fread(d,1,n,f)!=(size_t)n) return -1; fclose(f);
    if (ld32_h(d) != 0xfeedface) { fprintf(stderr,"not a 32-bit little-endian Mach-O (this runtime needs the i386 binary)\n"); return -1; }
    uint32_t nc = ld32_h(d+16), o = 28;
    for (uint32_t i=0;i<nc;i++){
        uint32_t cmd=ld32_h(d+o), cs=ld32_h(d+o+4);
        if (cmd==1){ uint32_t vm=ld32_h(d+o+24), vs=ld32_h(d+o+28), fo=ld32_h(d+o+32), fs=ld32_h(d+o+36);
            if (!strncmp((char*)d+o+8,"__TEXT",6)) *text_vm=vm;
            if (fs) memcpy(G+vm, d+fo, fs); (void)vs; }
        if (cmd==0x80000028) *entry_off = ld32_h(d+o+8);
        o += cs;
    }
    free(d); return 0;
}

static int trace_imports;
/* ------------------------------------------------------------ dispatch */
static GuestFnPtr find_fn(uint32_t a){
    unsigned lo=0, hi=guest_fn_count;
    while(lo<hi){ unsigned m=(lo+hi)/2; if(guest_fn_table[m].addr<a) lo=m+1; else hi=m; }
    return (lo<guest_fn_count && guest_fn_table[lo].addr==a) ? guest_fn_table[lo].fn : 0;
}
static const ImportStub *find_stub(uint32_t a){
    for (unsigned i=0;i<guest_stub_count;i++) if (guest_stubs[i].addr==a) return &guest_stubs[i];
    return 0;
}
static uint32_t fn_containing(uint32_t a){        /* lifted function whose start is the greatest <= a */
    unsigned lo=0, hi=guest_fn_count;
    while(lo<hi){ unsigned m=(lo+hi)/2; if(guest_fn_table[m].addr<=a) lo=m+1; else hi=m; }
    return lo ? guest_fn_table[lo-1].addr : 0;
}
void guest_fault(CPU *c, uint32_t pc, const char *why){
    fprintf(stderr,"[guest fault] pc=0x%x: %s (esp=%08x)\n", pc, why, c->r[4]);
    fprintf(stderr,"[guest fault] regs eax=%08x ecx=%08x edx=%08x ebx=%08x ebp=%08x esi=%08x edi=%08x\n", c->r[0],c->r[1],c->r[2],c->r[3],c->r[5],c->r[6],c->r[7]);
    fprintf(stderr,"[guest fault] stack scan for return addresses (function+offset):\n");
    int shown=0;
    for (uint32_t sp=c->r[4]; sp < c->r[4]+0x2000 && shown<14; sp+=4) {
        uint32_t v=ld32(sp);
        if (v>0x1cc0 && v<0x68c80) {
            uint8_t b5=G[v-5], b2=G[v-2], b6=G[v-6];       /* preceded by a call instruction? */
            if (b5==0xe8 || (b2==0xff) || (b6==0xff)) { uint32_t f=fn_containing(v); fprintf(stderr,"    F_%x+0x%x  (ret 0x%x, stack slot esp+0x%x)\n", f, v-f, v, sp-c->r[4]); shown++; }
        }
    }
    abort();
}
void guest_unimpl(CPU *c, uint32_t pc, const char *t){
    fprintf(stderr,"[guest] executed unlifted instruction @0x%x: %s\n", pc, t); abort();
}
/* ---- synthetic addresses for imported functions that the guest takes the address of (vtable slots, GOT) ---- */
#define SYNTH_BASE 0xF0000000u
static struct { const char *name; GuestFnPtr shim; } synth[4096]; static unsigned nsynth;
uint32_t rt_synth(const char *name, GuestFnPtr shim){
    for (unsigned i=0;i<nsynth;i++) if(!strcmp(synth[i].name,name)) return SYNTH_BASE+i*16;
    synth[nsynth].name=name; synth[nsynth].shim=shim; return SYNTH_BASE+(nsynth++)*16;
}
static void call_synth(CPU *c, uint32_t t){
    unsigned i=(t-SYNTH_BASE)/16;
    if (i>=nsynth) guest_fault(c,t,"call into unknown synthetic address");
    if (!synth[i].shim) { fprintf(stderr,"[guest] MISSING SHIM (via pointer): %s\n", synth[i].name); exit(3); }
    if (trace_imports) fprintf(stderr,"[import*] %s\n", synth[i].name);
    synth[i].shim(c); c->r[4]+=4;
}
void call_stub(CPU *c, uint32_t a){
    const ImportStub *s = find_stub(a);
    if (!s) guest_fault(c,a,"call into unknown stub");
    if (s->alias) {                         /* weak symbol the executable itself defines: dyld would bind to it */
        GuestFnPtr f = find_fn(s->alias); if(!f) guest_fault(c,a,"alias target not lifted"); f(c); return;
    }
    if (!s->shim) { fprintf(stderr,"[guest] MISSING SHIM: %s (stub 0x%x) - needs implementing\n", s->name, a); exit(3); }
    if (trace_imports) fprintf(stderr,"[import] %s\n", s->name);
    s->shim(c);
    c->r[4] += 4;                         /* emulate the stub's `ret` */
}
/* debugging aid: TIG_WATCH=hexaddr,hexaddr  prints a guest backtrace whenever one of those functions is entered through an indirect call */
static uint32_t watch_list[16]; static int nwatch = -1;
static void guest_backtrace(CPU *c, const char *tag, uint32_t fn){
    fprintf(stderr, "[watch] %s F_%x (thread %p) called from:\n", tag, fn, (void*)pthread_self());
    int shown = 0;
    for (uint32_t sp = c->r[4]; sp < c->r[4] + 0x2000 && shown < 10; sp += 4) {
        uint32_t v = ld32(sp);
        if (v > 0x1cc0 && v < 0x68c80) { uint8_t b5 = G[v-5], b2 = G[v-2], b6 = G[v-6];
            if (b5 == 0xe8 || b2 == 0xff || b6 == 0xff) { uint32_t f = fn_containing(v); fprintf(stderr, "    F_%x+0x%x (ret 0x%x)\n", f, v - f, v); shown++; } }
    }
}
void guest_call(CPU *c, uint32_t t){
    if (nwatch < 0) { nwatch = 0; const char *e = getenv("TIG_WATCH"); if (e) { char *b = strdup(e), *sv = 0; for (char *k = strtok_r(b, ",", &sv); k && nwatch < 16; k = strtok_r(0, ",", &sv)) watch_list[nwatch++] = (uint32_t)strtoul(k, 0, 16); } }
    for (int i = 0; i < nwatch; i++) if (watch_list[i] == t) { guest_backtrace(c, "indirect call to", t); break; }
    GuestFnPtr f = find_fn(t);
    if (f) { f(c); return; }
    if (t >= SYNTH_BASE) { call_synth(c, t); return; }
    if (find_stub(t)) { call_stub(c, t); return; }
    guest_fault(c, t, "indirect call to address that is neither a lifted function nor an import");
}
void guest_call_noret(CPU *c, uint32_t t){ guest_call(c, t); }

/* call a guest function from host code (callbacks, threads, ctors) */
uint32_t guest_invoke(CPU *c, uint32_t fn, int nargs, const uint32_t *args){
    uint32_t sp = c->r[4];
    for (int i=nargs-1;i>=0;i--){ sp-=4; st32(sp,args[i]); }
    sp-=4; st32(sp,0xdead0001u);
    c->r[4]=sp; guest_call(c, fn); c->r[4]=sp+4+4*nargs; return c->r[0];
}

/* ------------------------------------------------------------ binds (non-lazy pointers/data imports) */
static GuestFnPtr import_shim(const char *n){
    for (unsigned i=0;i<guest_import_count;i++) if(!strcmp(guest_imports[i].name,n)) return guest_imports[i].shim;
    return 0;
}
static struct { const char *name; uint32_t v; } resolved[1024]; static unsigned nres;
uint32_t rt_resolve(const char *n){
    for (unsigned i=0;i<nres;i++) if(!strcmp(resolved[i].name,n)) return resolved[i].v;
    uint32_t v; GuestFnPtr sh = import_shim(n);
    if (sh) v = rt_synth(n, sh);
    else if ((v = rt_data_symbol(n))) {}
    else if (!strncmp(n,"__ZT",4) || !strncmp(n,"__ZSt",5)) { v = gmalloc(512); memset(G+v,0,512); }  /* unknown data object */
    else v = rt_synth(n, 0);                /* function without a shim: reported if it is ever called */
    resolved[nres].name=n; resolved[nres++].v=v; return v;
}
static void do_binds(void){
    for (unsigned i=0;i<guest_bind_count;i++){
        const GuestBind *b=&guest_binds[i];
        uint32_t v = b->defined_addr ? b->defined_addr : rt_resolve(b->name);
        st32(b->slot, v + (uint32_t)b->addend);
    }
}

const char *rt_resources_dir = "./Resources";
void rt_set_trace(int on){ trace_imports = on; }

void rt_coverage(void){
    unsigned have=0, miss=0;
    for (unsigned i=0;i<guest_stub_count;i++){ if(!guest_stubs[i].name) continue; if(guest_stubs[i].shim||guest_stubs[i].alias) have++; else miss++; }
    printf("imports: %u implemented, %u missing\n", have, miss);
    for (unsigned i=0;i<guest_stub_count;i++) if(guest_stubs[i].name && !guest_stubs[i].shim && !guest_stubs[i].alias) printf("  missing: %s\n", guest_stubs[i].name);
}

int rt_boot(const char *binpath, CPU *c, uint32_t *main_addr){
    G = mmap(0, 1ull<<32, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANON|MAP_NORESERVE, -1, 0);
    if (G==MAP_FAILED){ perror("mmap guest space"); return -1; }
    uint32_t eo=0, tv=0;
    if (load_macho(binpath,&eo,&tv)) return -1;
    do_binds();
    memset(c,0,sizeof *c);
    c->r[4] = 0x7ff00000u;                      /* guest stack top */
    *main_addr = tv + eo;
    return 0;
}

/* ------------------------------------------------------------ 32-bit tokens for 64-bit host objects */
static void *htab[4096]; static unsigned nh;
uint32_t rt_htok(void *p){
    if (!p) return 0;
    for (unsigned i=0;i<nh;i++) if (htab[i]==p) return 0x1000+i;
    if (nh>=4096) { fprintf(stderr,"handle table full\n"); abort(); }
    htab[nh]=p; return 0x1000+nh++;
}
void *rt_hptr(uint32_t t){ return (t>=0x1000 && t<0x1000+nh) ? htab[t-0x1000] : 0; }

/* diagnostics for the custom-level picker: print the menu object's picker fields when they change */
void guest_dbg(CPU *c, uint32_t fn){
    if (fn == 0x162ec) {
        uint32_t t = ld32(c->r[4] + 4); static uint32_t l158 = ~0u, l15c = ~0u, l144 = ~0u; static int l160 = -1; static unsigned calls;
        uint32_t a = ld32(t + 0x158), b = ld32(t + 0x15c), d = ld32(t + 0x144); int e = G[t + 0x160]; calls++;
        if (a != l158 || b != l15c || e != l160 || d != l144) {
            fprintf(stderr, "[dbg] menu update #%u this=%x thread158=%x path15c=%x done160=%d sel144=%u\n", calls, t, a, b, e, d);
            l158 = a; l15c = b; l160 = e; l144 = d;
        }
    } else if (fn == 0x1cf7c) fprintf(stderr, "[dbg] picker worker thread: start\n");
    else if (fn == 0x1cf94) fprintf(stderr, "[dbg] picker worker: body\n");
    else fprintf(stderr, "[dbg] enter F_%x\n", fn);
}
