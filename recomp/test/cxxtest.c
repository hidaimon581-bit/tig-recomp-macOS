/* Unit tests for the C++ runtime layer (shims_cxx.c), run on the guest memory model. */
#define _GNU_SOURCE
#include "rt.h"
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <assert.h>

/* the generated tables are not needed here */
const GuestFn guest_fn_table[1]; const unsigned guest_fn_count = 0;
const ImportStub guest_stubs[1]; const unsigned guest_stub_count = 0;
const GuestBind guest_binds[1]; const unsigned guest_bind_count = 0;
const ImportName guest_imports[1]; const unsigned guest_import_count = 0;
const uint32_t guest_init_funcs[1]; const unsigned guest_init_count = 0;

#define DECL(n) extern void shim##n(CPU*)
DECL(__ZSt29_Rb_tree_insert_and_rebalancebPSt18_Rb_tree_node_baseS0_RS_); DECL(__ZSt28_Rb_tree_rebalance_for_erasePSt18_Rb_tree_node_baseRS_);
DECL(__ZSt18_Rb_tree_incrementPSt18_Rb_tree_node_base); DECL(__ZSt18_Rb_tree_decrementPSt18_Rb_tree_node_base);
DECL(__ZNSsC1EPKcRKSaIcE); DECL(__ZNSsC1ERKSs); DECL(__ZNSsD2Ev); DECL(__ZNSs6appendEPKcm); DECL(__ZNSs6appendERKSs);
DECL(___cxa_allocate_exception); DECL(___cxa_throw); DECL(___cxa_begin_catch); DECL(___cxa_end_catch); DECL(__Unwind_Resume); DECL(___dynamic_cast);

static CPU cpu; static int fails;
#define CHECK(x) do{ if(!(x)){ printf("  FAIL line %d: %s\n", __LINE__, #x); fails++; } }while(0)

/* call a shim like lifted code would: push args right-to-left, push return address, run, caller pops */
static uint32_t callsh(void (*f)(CPU*), int n, ...){
    uint32_t a[8]; __builtin_va_list ap; __builtin_va_start(ap, n); for(int i=0;i<n;i++) a[i]=__builtin_va_arg(ap,uint32_t); __builtin_va_end(ap);
    uint32_t sp = cpu.r[4];
    for (int i=n-1;i>=0;i--){ sp-=4; st32(sp,a[i]); }
    sp-=4; st32(sp,0xdead); cpu.r[4]=sp; f(&cpu); cpu.r[4]=sp+4+4*n; return cpu.r[0];
}

/* ---------------------------------------------------------------- red-black tree vs reference model */
#define KEY(n) ld32((n)+16)
static int bh(uint32_t n, int *bad){          /* black height, checks red-red */
    if (!n) return 1;
    uint32_t l=ld32(n+8), r=ld32(n+12);
    if (ld32(n)==0 && ((l && ld32(l)==0) || (r && ld32(r)==0))) *bad=1;
    if (l && ld32(l+4)!=n) *bad=1; if (r && ld32(r+4)!=n) *bad=1;
    if (l && KEY(l)>=KEY(n)) *bad=1; if (r && KEY(r)<=KEY(n)) *bad=1;
    int a=bh(l,bad), b=bh(r,bad); if (a!=b) *bad=1; return a + (ld32(n)==1);
}
static void test_rbtree(void){
    printf("rb-tree: random insert/erase vs sorted-array model, with structural invariants\n");
    uint32_t hdr = gmalloc(32); memset(G+hdr,0,32); st32(hdr,0); st32(hdr+4,0); st32(hdr+8,hdr); st32(hdr+12,hdr);
    enum { N = 4096 }; static int present[N]; int count = 0; srand(12345);
    for (int op=0; op<60000; op++){
        int k = rand()%N;
        if (!present[k]) {                                  /* insert */
            uint32_t x = gmalloc(32), p = hdr; int left = 1, cur = ld32(hdr+4);
            while (cur){ p = cur; left = k < (int)KEY(cur); cur = left ? ld32(cur+8) : ld32(cur+12); }
            st32(x+16,k); if (p==hdr) left = 1;
            callsh(shim__ZSt29_Rb_tree_insert_and_rebalancebPSt18_Rb_tree_node_baseS0_RS_,4,left,x,p,hdr);
            present[k]=1; count++;
        } else {                                            /* erase */
            uint32_t n = ld32(hdr+4); while ((int)KEY(n)!=k) n = k < (int)KEY(n) ? ld32(n+8) : ld32(n+12);
            uint32_t y = callsh(shim__ZSt28_Rb_tree_rebalance_for_erasePSt18_Rb_tree_node_baseRS_,2,n,hdr); gfree(y);
            present[k]=0; count--;
        }
        if (op % 97 == 0 || op > 59990) {
            int bad = 0; uint32_t root = ld32(hdr+4);
            if (root) { if (ld32(root)!=1) bad=1; if (ld32(root+4)!=hdr) bad=1; bh(root,&bad); }
            /* in-order walk with the shim's increment must equal the model */
            int seen=0, prev=-1; uint32_t n = ld32(hdr+8);   /* leftmost */
            if (!count) { if (ld32(hdr+8)!=hdr || ld32(hdr+12)!=hdr) bad=1; }
            else { while (n != hdr){ if ((int)KEY(n)<=prev) bad=1; prev=KEY(n); seen++; n=callsh(shim__ZSt18_Rb_tree_incrementPSt18_Rb_tree_node_base,1,n); } if (seen!=count) bad=1;
                   int sd=0; n=callsh(shim__ZSt18_Rb_tree_decrementPSt18_Rb_tree_node_base,1,hdr);     /* end()-1 == rightmost */
                   if (n!=ld32(hdr+12)) bad=1; prev=1<<30; while(1){ if((int)KEY(n)>=prev) bad=1; prev=KEY(n); sd++; if(n==ld32(hdr+8)) break; n=callsh(shim__ZSt18_Rb_tree_decrementPSt18_Rb_tree_node_base,1,n);} if(sd!=count) bad=1; }
            if (bad) { printf("  FAIL at op %d (count %d)\n", op, count); fails++; return; }
        }
    }
    printf("  ok (%d elements remain, 60000 mixed ops)\n", count);
}

/* ---------------------------------------------------------------- COW string */
static void test_string(void){
    printf("std::string: construct / copy-on-write sharing / append / destroy\n");
    extern uint32_t rt_data_symbol(const char*);
    uint32_t er = rt_data_symbol("__ZNSs4_Rep20_S_empty_rep_storageE");
    uint32_t s1 = gmalloc(4), s2 = gmalloc(4), s3 = gmalloc(4), lit = gstrdup_host("hello");
    callsh(shim__ZNSsC1EPKcRKSaIcE,3,s1,lit,0);
    CHECK(!strcmp(GPTR(ld32(s1)),"hello")); CHECK(ld32(ld32(s1)-12)==5);
    callsh(shim__ZNSsC1ERKSs,2,s2,s1);                          /* shares the rep */
    CHECK(ld32(s2)==ld32(s1)); CHECK(ld32(ld32(s1)-4)==1);      /* refcount 1 == two owners */
    callsh(shim__ZNSs6appendEPKcm,3,s2,gstrdup_host(", world"),7);   /* must unshare */
    CHECK(!strcmp(GPTR(ld32(s2)),"hello, world")); CHECK(!strcmp(GPTR(ld32(s1)),"hello")); CHECK(ld32(s2)!=ld32(s1));
    CHECK(ld32(ld32(s1)-4)==0);                                  /* s1 owns its rep alone again */
    callsh(shim__ZNSs6appendERKSs,2,s1,s2);                      /* "hello" + "hello, world" */
    CHECK(!strcmp(GPTR(ld32(s1)),"hellohello, world")); CHECK(ld32(ld32(s1)-12)==17);
    for (int i=0;i<200;i++) callsh(shim__ZNSs6appendEPKcm,3,s1,lit,5);   /* growth across reallocations */
    CHECK(ld32(ld32(s1)-12)==17+1000); CHECK(GPTR(ld32(s1))[17+1000]==0);
    callsh(shim__ZNSsC1EPKcRKSaIcE,3,s3,gstrdup_host(""),0);     /* empty string uses the shared empty rep */
    CHECK(ld32(s3)==er+12); callsh(shim__ZNSs6appendEPKcm,3,s3,lit,5); CHECK(!strcmp(GPTR(ld32(s3)),"hello"));
    callsh(shim__ZNSsD2Ev,1,s1); callsh(shim__ZNSsD2Ev,1,s2); callsh(shim__ZNSsD2Ev,1,s3);
    printf("  ok\n");
}

/* ---------------------------------------------------------------- type_info + exceptions */
extern uint32_t rt_data_symbol(const char*);
static uint32_t mk_class(uint32_t vt, const char *name){ uint32_t t=gmalloc(32); memset(G+t,0,32); st32(t,vt+8); st32(t+4,gstrdup_host(name)); return t; }
static uint32_t mk_si(uint32_t vt, const char *name, uint32_t base){ uint32_t t=mk_class(vt,name); st32(t+8,base); return t; }
static uint32_t mk_ptr(uint32_t vt, const char *name, uint32_t pointee){ uint32_t t=mk_class(vt,name); st32(t+8,0); st32(t+12,pointee); return t; }
static uint32_t mk_vmi(uint32_t vt,const char *name,int n,uint32_t*bases,int*offs){ uint32_t t=gmalloc(16+8*n); memset(G+t,0,16+8*n); st32(t,vt+8); st32(t+4,gstrdup_host(name)); st32(t+12,n); for(int i=0;i<n;i++){ st32(t+16+8*i,bases[i]); st32(t+20+8*i,((uint32_t)offs[i]<<8)|2);} return t; }

static uint32_t g_ti_std, g_ti_io, g_ti_fnf, g_ti_ptrIO, g_ti_other, g_ti_mi;
static int cleanup_ran, caught_kind, caught_ok; static uint32_t caught_val;

/* Frames written exactly in the shape the lifter emits: after a call, `if(UNW(c)) { land or return }` */
static int32_t ACT_CLEAN[]  = { 0,0,0, 0x7fffffff };
static int32_t ACT_CATCH_IO[16];       /* catch(IOException&) then cleanup, filled at runtime */
static int32_t ACT_CATCH_PTR[16];
static int32_t ACT_CATCH_STD[16];
static int32_t ACT_ALL[]    = { 1,2,0, 0x7fffffff };
static void f_thrower(CPU *c){                 /* throw FileNotFoundException(42)  (mode 0)  or  throw (FileNotFoundException*)0xBEEF (mode 1) */
    uint32_t mode = ld32(c->r[4]+4);
    uint32_t obj = callsh(shim___cxa_allocate_exception,1,4);
    st32(obj, mode == 0 ? 42 : 0xBEEF);
    uint32_t ti = mode == 0 ? g_ti_fnf : g_ti_ptrIO;
    c->r[4]-=4; st32(c->r[4],0); c->r[4]-=4; st32(c->r[4],ti); c->r[4]-=4; st32(c->r[4],obj); c->r[4]-=4; st32(c->r[4],0xA2);   /* args + return address */
    shim___cxa_throw(c);                           /* shim returns normally; it only sets the unwind flag */
    if (UNW(c)) return;                            /* exactly what the lifter emits after every call: propagate without popping */
    c->r[4]+=4;
}
static void call_thrower(CPU *c, uint32_t mode, int32_t *landing_actions, int *landed){   /* a call site WITH a landing pad */
    uint32_t _sp=c->r[4],_b=c->r[3],_s=c->r[6],_d=c->r[7],_p=c->r[5];
    c->r[4]-=4; st32(c->r[4],mode); c->r[4]-=4; st32(c->r[4],0xCAFE);        /* arg, return address */
    f_thrower(c);
    if (UNW(c)) { if (unwind_land(c,landing_actions)) { c->r[4]=_sp; c->r[3]=_b; c->r[6]=_s; c->r[7]=_d; c->r[5]=_p; *landed=1; } return; }
}
static void test_exceptions(void){
    printf("exceptions: throw / match (class, base, pointer, catch-all, cleanup) / begin+end_catch\n");
    uint32_t vt_c = rt_data_symbol("__ZTVN10__cxxabiv117__class_type_infoE"), vt_si = rt_data_symbol("__ZTVN10__cxxabiv120__si_class_type_infoE");
    uint32_t vt_p = rt_data_symbol("__ZTVN10__cxxabiv119__pointer_type_infoE"), vt_v = rt_data_symbol("__ZTVN10__cxxabiv121__vmi_class_type_infoE");
    g_ti_std = rt_data_symbol("__ZTISt9exception");                           /* library typeinfo */
    g_ti_io  = mk_si(vt_si,"11IOException", g_ti_std);                         /* IOException : std::exception */
    g_ti_fnf = mk_si(vt_si,"21FileNotFoundException", g_ti_io);                /* FileNotFound : IOException   */
    g_ti_other = mk_class(vt_c,"5Other");
    uint32_t bases[2] = { g_ti_other, g_ti_io }; int offs[2] = { 0, 8 };
    g_ti_mi = mk_vmi(vt_v,"2MI",2,bases,offs);                                 /* MI : Other, IOException(at +8) */
    g_ti_ptrIO = mk_ptr(vt_p,"P21FileNotFoundException", g_ti_fnf);            /* FileNotFoundException*        */
    uint32_t ptr_IO = mk_ptr(vt_p,"P11IOException", g_ti_io);
    uint32_t slot_io = gmalloc(4); st32(slot_io, g_ti_io); uint32_t slot_ptr = gmalloc(4); st32(slot_ptr, ptr_IO);
    uint32_t slot_std = gmalloc(4); st32(slot_std, g_ti_std); uint32_t slot_other = gmalloc(4); st32(slot_other, g_ti_other);
    int32_t io[] = { 1,1,1,(int32_t)slot_io,1, 0,0,0, 0x7fffffff };  memcpy(ACT_CATCH_IO,io,sizeof io);
    int32_t pt[] = { 1,1,1,(int32_t)slot_ptr,1, 0,0,0, 0x7fffffff }; memcpy(ACT_CATCH_PTR,pt,sizeof pt);
    int32_t st[] = { 1,1,1,(int32_t)slot_std,1, 0,0,0, 0x7fffffff }; memcpy(ACT_CATCH_STD,st,sizeof st);

    int landed; uint32_t save_esp = cpu.r[4];
    /* 1. thrown FileNotFoundException, handler for IOException (a base): lands as catch, selector 1, adjusted ptr */
    landed=0; cpu.r[3]=0x33; cpu.r[6]=0x66; cpu.r[7]=0x77; cpu.r[5]=0x55;
    call_thrower(&cpu,0,ACT_CATCH_IO,&landed);
    CHECK(landed); CHECK(cpu.unwind==0); CHECK(cpu.r[2]==1);
    uint32_t h = cpu.r[0]; uint32_t objp = callsh(shim___cxa_begin_catch,1,h); CHECK(ld32(objp)==42);
    CHECK(cpu.r[4]==save_esp); CHECK(cpu.r[3]==0x33 && cpu.r[6]==0x66 && cpu.r[7]==0x77 && cpu.r[5]==0x55);   /* callee-saved regs and esp restored */
    callsh(shim___cxa_end_catch,0); CHECK(cpu.caught==0);
    /* 2. same exception, handler only for std::exception (two levels up): matches via base chain */
    cpu.r[4]=save_esp; landed=0; call_thrower(&cpu,0,ACT_CATCH_STD,&landed); CHECK(landed && cpu.r[2]==1);
    callsh(shim___cxa_begin_catch,1,cpu.r[0]); callsh(shim___cxa_end_catch,0);
    /* 3. handler for an unrelated type + cleanup: lands as cleanup (selector 0), exception stays in flight for _Unwind_Resume */
    { uint32_t slot_o2=gmalloc(4); st32(slot_o2,g_ti_other); int32_t a[]={1,1,1,(int32_t)slot_o2,1, 0,0,0, 0x7fffffff};
      cpu.r[4]=save_esp; landed=0; call_thrower(&cpu,0,a,&landed); CHECK(landed && cpu.r[2]==0); uint32_t hh=cpu.r[0];
      callsh(shim__Unwind_Resume,1,hh); CHECK(cpu.unwind==1 && cpu.exc==hh);          /* propagate to the next frame */
      landed=0; cpu.unwind=1; { uint32_t sp=cpu.r[4]; (void)sp; }
      CHECK(unwind_land(&cpu,ACT_ALL)==1); CHECK(cpu.unwind==0);                          /* outer catch(...) takes it */
      callsh(shim___cxa_begin_catch,1,cpu.r[0]); callsh(shim___cxa_end_catch,0); }
    /* 4. nothing matches and no cleanup: propagates (unwind_land returns 0, flag stays set) */
    { uint32_t slot_o2=gmalloc(4); st32(slot_o2,g_ti_other); int32_t a[]={1,1,1,(int32_t)slot_o2,1, 0x7fffffff};
      cpu.r[4]=save_esp; landed=0; call_thrower(&cpu,0,a,&landed); CHECK(!landed); CHECK(cpu.unwind==1); cpu.unwind=0; }
    /* 5. throwing a pointer: catch (IOException*) accepts FileNotFoundException* (derived-to-base), value delivered */
    cpu.r[4]=save_esp; landed=0; call_thrower(&cpu,1,ACT_CATCH_PTR,&landed); CHECK(landed && cpu.r[2]==1);
    { uint32_t v = callsh(shim___cxa_begin_catch,1,cpu.r[0]); CHECK(v==0xBEEF); caught_val=v; }
    callsh(shim___cxa_end_catch,0);
    /* 6. dynamic_cast across multiple inheritance: object of type MI (Other@0, IOException@8) */
    { uint32_t vt = gmalloc(32); memset(G+vt,0,32); st32(vt+8,0); st32(vt+12,g_ti_mi);      /* vptr[-8]=offset_to_top, vptr[-4]=typeinfo */
      uint32_t obj = gmalloc(32); st32(obj, vt+16);
      CHECK(callsh(shim___dynamic_cast,4,obj,g_ti_other,g_ti_io,0)==obj+8);                  /* Other* -> IOException* adjusts +8 */
      CHECK(callsh(shim___dynamic_cast,4,obj,g_ti_other,g_ti_std,0)==obj+8);
      CHECK(callsh(shim___dynamic_cast,4,obj,g_ti_other,g_ti_fnf,0)==0);                     /* not a FileNotFoundException */
      CHECK(callsh(shim___dynamic_cast,4,0,g_ti_other,g_ti_io,0)==0); }
    printf("  done\n");
}

DECL(__ZNSt14basic_ifstreamIcSt11char_traitsIcEEC1EPKcSt13_Ios_Openmode); DECL(__ZNSt14basic_ifstreamIcSt11char_traitsIcEE5closeEv);
DECL(__ZNSt14basic_ifstreamIcSt11char_traitsIcEED2Ev); DECL(__ZNSi4readEPci); DECL(__ZNSi5tellgEv); DECL(__ZNSi5seekgExSt12_Ios_Seekdir);
DECL(__ZNSi6ignoreEi); DECL(__ZNSi5seekgESt4fposI11__mbstate_tE);
static void test_ifstream(void){
    printf("std::ifstream/istream: open, read, tellg, seekg (both forms), ignore, EOF, failed open\n");
    FILE *f = fopen("/tmp/tig_if.bin","wb"); for (int i=0;i<1000;i++) fputc(i&0xff,f); fclose(f);
    uint32_t is = gmalloc(0x20c), buf = gmalloc(64), name = gstrdup_host("/tmp/tig_if.bin");
    callsh(shim__ZNSt14basic_ifstreamIcSt11char_traitsIcEEC1EPKcSt13_Ios_Openmode,3,is,name,8);
    /* exactly what the game does after construction: state word at [[is-0xc] + is + 0x14] */
    uint32_t ios = is + ld32(ld32(is)-12);  CHECK(ld32(ios+0x14)==0);
    callsh(shim__ZNSi4readEPci,3,is,buf,16); CHECK(ld32(is+4)==16); for(int i=0;i<16;i++) CHECK(G[buf+i]==i);
    uint32_t sret = gmalloc(136); callsh(shim__ZNSi5tellgEv,2,sret,is); CHECK(ld32(sret)==16 && ld32(sret+4)==0);
    callsh(shim__ZNSi5seekgExSt12_Ios_Seekdir,4,is,500,0,0); callsh(shim__ZNSi5tellgEv,2,sret,is); CHECK(ld32(sret)==500);
    callsh(shim__ZNSi4readEPci,3,is,buf,4); CHECK(G[buf]==(500&0xff) && G[buf+3]==((503)&0xff));
    callsh(shim__ZNSi6ignoreEi,2,is,10); CHECK(ld32(is+4)==10); callsh(shim__ZNSi5tellgEv,2,sret,is); CHECK(ld32(sret)==514);
    callsh(shim__ZNSi5seekgExSt12_Ios_Seekdir,4,is,-100,0xffffffff,2);   /* from end: 1000-100 = 900 */
    callsh(shim__ZNSi5tellgEv,2,sret,is); CHECK(ld32(sret)==900);
    callsh(shim__ZNSi4readEPci,3,is,buf,64); CHECK(ld32(is+4)==64);       /* 900..963 ok */
    callsh(shim__ZNSi4readEPci,3,is,buf,64); CHECK(ld32(is+4)==36); CHECK(ld32(ios+0x14)&2); CHECK(ld32(ios+0x14)&4);  /* short read -> eof|fail */
    callsh(shim__ZNSt14basic_ifstreamIcSt11char_traitsIcEE5closeEv,1,is);
    uint32_t is2 = gmalloc(0x20c); callsh(shim__ZNSt14basic_ifstreamIcSt11char_traitsIcEEC1EPKcSt13_Ios_Openmode,3,is2,gstrdup_host("/nonexistent/x"),8);
    CHECK(ld32(is2+0x80+0x14)&4);                                          /* failbit: the game's "file not found" test */
    callsh(shim__ZNSt14basic_ifstreamIcSt11char_traitsIcEED2Ev,1,is2);
    printf("  ok\n");
}
int main(void){
    G = mmap(0, 1ull<<32, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANON|MAP_NORESERVE, -1, 0);
    memset(&cpu,0,sizeof cpu); cpu.r[4]=0x7ff00000u;
    test_rbtree(); test_string(); test_exceptions(); test_ifstream();
    printf("%s\n", fails ? "FAILURES" : "all C++ runtime tests passed"); return fails != 0;
}
