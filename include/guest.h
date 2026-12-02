#pragma once
#include <stdint.h>
#include <string.h>
#include <math.h>

typedef union { float f[4]; double d[2]; uint32_t u[4]; uint64_t q[2]; uint8_t b[16]; } XMM;

typedef struct CPU {
    uint32_t r[8];      /* eax ecx edx ebx esp ebp esi edi */
    XMM      x[8];
    double   st[8];     /* x87 register file (only used for float/double returns) */
    int      top;
    int      df;
    int      unwind;    /* C++ exception propagating through lifted frames */
    uint32_t exc;       /* guest address of the in-flight exception header */
    uint32_t caught;    /* stack of caught exceptions (linked via header) */
    void    *thread;    /* per-guest-thread host data */
} CPU;

typedef void (*GuestFnPtr)(CPU *);
typedef struct { uint32_t addr; GuestFnPtr fn; } GuestFn;
typedef struct { uint32_t addr; const char *name; GuestFnPtr shim; uint32_t alias; } ImportStub;
typedef struct { const char *name; GuestFnPtr shim; } ImportName;
typedef struct { uint32_t slot; const char *name; uint32_t defined_addr; int32_t addend; } GuestBind;

extern const GuestFn guest_fn_table[]; extern const unsigned guest_fn_count;
extern const ImportStub guest_stubs[];  extern const unsigned guest_stub_count;
extern const GuestBind guest_binds[];   extern const unsigned guest_bind_count;
extern const ImportName guest_imports[]; extern const unsigned guest_import_count;
extern const uint32_t guest_init_funcs[]; extern const unsigned guest_init_count;
#define UNW(c) __builtin_expect((c)->unwind,0)
int unwind_land(CPU *c, const int32_t *actions);

/* flat 4 GiB guest address space; guest pointers are 32-bit offsets into it */
extern uint8_t *G;
static inline uint8_t  ld8 (uint32_t a){ return G[a]; }
static inline uint16_t ld16(uint32_t a){ uint16_t v; memcpy(&v,G+a,2); return v; }
static inline uint32_t ld32(uint32_t a){ uint32_t v; memcpy(&v,G+a,4); return v; }
static inline uint64_t ld64(uint32_t a){ uint64_t v; memcpy(&v,G+a,8); return v; }
static inline float    ldf (uint32_t a){ float v;    memcpy(&v,G+a,4); return v; }
static inline double   ldd (uint32_t a){ double v;   memcpy(&v,G+a,8); return v; }
static inline XMM      ldx (uint32_t a){ XMM v;      memcpy(&v,G+a,16); return v; }
static inline void st8 (uint32_t a, uint8_t  v){ G[a]=v; }
static inline void st16(uint32_t a, uint16_t v){ memcpy(G+a,&v,2); }
static inline void st32(uint32_t a, uint32_t v){ memcpy(G+a,&v,4); }
static inline void st64(uint32_t a, uint64_t v){ memcpy(G+a,&v,8); }
static inline void stf (uint32_t a, float    v){ memcpy(G+a,&v,4); }
static inline void std_(uint32_t a, double   v){ memcpy(G+a,&v,8); }
static inline void std (uint32_t a, double   v){ memcpy(G+a,&v,8); }
static inline void stx (uint32_t a, XMM      v){ memcpy(G+a,&v,16); }

#define PARITY(v) (!__builtin_parity((uint8_t)(v)))
#define CVTT(x)  cvtt_(x)
#define CVTR(x)  cvtr_(x)
static inline int32_t cvtt_(double x){ return (x!=x || x>=2147483648.0 || x<-2147483648.0) ? (int32_t)0x80000000 : (int32_t)x; }
static inline int32_t cvtr_(double x){ return cvtt_(nearbyint(x)); }
#define SQRT_f(x) sqrtf(x)
#define SQRT_d(x) sqrt(x)

#define FST(i)   (c->st[(c->top+(i))&7])
#define FPUSH(v) do{ double _v=(v); c->top=(c->top-1)&7; c->st[c->top]=_v; }while(0)
#define FPOP()   do{ c->top=(c->top+1)&7; }while(0)

void guest_call(CPU *c, uint32_t target);          /* indirect call: ret addr already pushed */
void guest_call_noret(CPU *c, uint32_t target);    /* indirect tail jump */
void call_stub(CPU *c, uint32_t stub_addr);        /* import call: ret addr already pushed; pops it */
void guest_fault(CPU *c, uint32_t pc, const char *why);
void guest_dbg(CPU *c, uint32_t fn);
void guest_unimpl(CPU *c, uint32_t pc, const char *text);
#define UNIMPL(c,pc,t) guest_unimpl((c),(pc),(t))
void guest_lock(void); void guest_unlock(void);
#define GLOCK()   guest_lock()
#define GUNLOCK() guest_unlock()

/* shim helpers: read cdecl args off the guest stack (esp points at return address) */
#define ARG32(c,n) ld32((c)->r[4]+4+4*(n))
#define ARGF(c,n)  ldf((c)->r[4]+4+4*(n))
#define ARGD(c,n)  ldd((c)->r[4]+4+4*(n))
#define RET32(c,v) ((c)->r[0]=(uint32_t)(v))
#define RETD(c,v)  do{ double _v=(v); (c)->top=((c)->top-1)&7; (c)->st[(c)->top]=_v; }while(0)
