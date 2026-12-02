/* libc / libm / pthread shims for the guest (32-bit cdecl ABI). Each shim reads its args off the
   guest stack (esp -> return address) and returns via eax/edx (ints) or the x87 stack (floats). */
#define _GNU_SOURCE
#include "rt.h"
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <pthread.h>
#include <sys/time.h>
#include <unistd.h>
#include <ctype.h>
#include <wchar.h>
#include <strings.h>
#include <errno.h>

#define S(name) void shim##name(CPU *c)
#define A(n) ARG32(c,n)

/* ---- guest FILE* are small integer tokens -> host FILE* ---- */
static FILE *files[256]; static int nfiles = 4;
uint32_t rt_ftok(FILE *f){ if(!f) return 0; for(int i=1;i<nfiles;i++) if(files[i]==f) return i; files[nfiles]=f; return nfiles++; }
static FILE *hf(uint32_t t){ return (t && t < 256) ? files[t] : 0; }
FILE *rt_file(uint32_t t){ return hf(t); }
static void io_init(void){ if(!files[1]){ files[1]=stdin; files[2]=stdout; files[3]=stderr; } }
__attribute__((constructor)) static void io_ctor(void){ io_init(); }

/* ---- memory / strings ---- */
S(_malloc){ RET32(c, gmalloc(A(0))); }
S(_free){ gfree(A(0)); }
S(_memcpy){ memcpy(GPTR(A(0)),GPTR(A(1)),A(2)); RET32(c,A(0)); }
S(_memmove){ memmove(GPTR(A(0)),GPTR(A(1)),A(2)); RET32(c,A(0)); }
S(_memset){ memset(GPTR(A(0)),A(1),A(2)); RET32(c,A(0)); }
S(_memcmp){ RET32(c, memcmp(GPTR(A(0)),GPTR(A(1)),A(2))); }
S(___bzero){ memset(GPTR(A(0)),0,A(1)); }
S(_strlen){ RET32(c, strlen(GPTR(A(0)))); }
S(_strcmp){ RET32(c, strcmp(GPTR(A(0)),GPTR(A(1)))); }
S(_strncasecmp){ RET32(c, strncasecmp(GPTR(A(0)),GPTR(A(1)),A(2))); }
S(_strcpy){ strcpy(GPTR(A(0)),GPTR(A(1))); RET32(c,A(0)); }
S(_strncpy){ strncpy(GPTR(A(0)),GPTR(A(1)),A(2)); RET32(c,A(0)); }
S(_strchr){ char *r=strchr(GPTR(A(0)),(int)A(1)); RET32(c, r ? (uint32_t)(r-(char*)G) : 0); }
S(_wcslen){ uint32_t p=A(0),n=0; while(ld32(p+4*n)) n++; RET32(c,n); }
S(___toupper){ RET32(c, toupper((int)A(0))); }
S(_atoi){ RET32(c, atoi(GPTR(A(0)))); }
S(_atol){ RET32(c, (int32_t)atol(GPTR(A(0)))); }
S(_atof){ RETD(c, atof(GPTR(A(0)))); }
S(_strtol){ char *e; long v=strtol(GPTR(A(0)),&e,(int)A(2)); if(A(1)) st32(A(1),(uint32_t)(e-(char*)G)); RET32(c,(int32_t)v); }
S(_strtod_UNIX2003){ char *e; double v=strtod(GPTR(A(0)),&e); if(A(1)) st32(A(1),(uint32_t)(e-(char*)G)); RETD(c,v); }

/* ---- 64-bit helpers (compiler runtime) ---- */
S(___divdi3){ int64_t a=(int64_t)(((uint64_t)A(1)<<32)|A(0)), b=(int64_t)(((uint64_t)A(3)<<32)|A(2)); int64_t r=b?a/b:0; c->r[0]=(uint32_t)r; c->r[2]=(uint32_t)((uint64_t)r>>32); }
S(___udivdi3){ uint64_t a=((uint64_t)A(1)<<32)|A(0), b=((uint64_t)A(3)<<32)|A(2); uint64_t r=b?a/b:0; c->r[0]=(uint32_t)r; c->r[2]=(uint32_t)(r>>32); }

/* ---- math (i386 returns float/double in st(0)) ---- */
S(_sin){ RETD(c, sin(ARGD(c,0))); }
S(_cos){ RETD(c, cos(ARGD(c,0))); }
S(_atan2f){ RETD(c, (double)atan2f(ARGF(c,0),ARGF(c,1))); }
S(_ceilf){ RETD(c, (double)ceilf(ARGF(c,0))); }
S(_floorf){ RETD(c, (double)floorf(ARGF(c,0))); }
S(_rand){ RET32(c, rand()); }
S(_srand){ srand(A(0)); }

/* ---- time ---- */
S(_gettimeofday){ struct timeval tv; gettimeofday(&tv,0); if(A(0)){ st32(A(0),(uint32_t)tv.tv_sec); st32(A(0)+4,(uint32_t)tv.tv_usec);} RET32(c,0); }
S(_nanosleep_UNIX2003){ struct timespec ts={ (time_t)ld32(A(0)), (long)ld32(A(0)+4) }; nanosleep(&ts,0); RET32(c,0); }

/* ---- process ---- */
S(_exit){ fflush(0); _exit((int)A(0)); }
S(___stack_chk_fail){ fprintf(stderr,"guest stack smash detected\n"); abort(); }
S(___assert_rtn){ fprintf(stderr,"guest assert: %s (%s:%d) %s\n",GPTR(A(0)),GPTR(A(1)),A(2),GPTR(A(3))); abort(); }
static uint32_t errno_addr;
S(___error){ if(!errno_addr) errno_addr=gmalloc(4); st32(errno_addr,errno); RET32(c,errno_addr); }
S(___cxa_atexit){ RET32(c,0); /* guest-side static destructors are not run at exit */ }
S(___cxa_guard_acquire){ RET32(c, ld8(A(0))==0); }
S(___cxa_guard_release){ st8(A(0),1); }
S(_chdir){ RET32(c, chdir(GPTR(A(0)))); }
S(_remove){ RET32(c, remove(GPTR(A(0)))); }
S(_rename){ RET32(c, rename(GPTR(A(0)),GPTR(A(1)))); }

/* ---- C++ allocation ---- */
S(__Znwm){ RET32(c, gmalloc(A(0))); }
S(__Znam){ RET32(c, gmalloc(A(0))); }
S(__ZdlPv){ gfree(A(0)); }
S(__ZdaPv){ gfree(A(0)); }

/* ---- printf family: format with guest varargs ---- */
static int gformat(char *out, size_t cap, uint32_t fmt, uint32_t ap){
    const char *f=GPTR(fmt); size_t n=0; char tmp[512];
    #define PUT(s) do{ const char*_s=(s); size_t _l=strlen(_s); for(size_t _i=0;_i<_l;_i++){ if(n+1<cap) out[n]=_s[_i]; n++; } }while(0)
    for(;*f;f++){
        if(*f!='%'){ char b[2]={*f,0}; PUT(b); continue; }
        char spec[32]; int sl=0; spec[sl++]=*f++;
        while(strchr("-+ #0123456789.",*f) && sl<20) spec[sl++]=*f++;
        int lng=0; while(*f=='l'||*f=='h'||*f=='z'){ if(*f=='l') lng++; f++; }
        char cv=*f; spec[sl++]=cv; spec[sl]=0;
        switch(cv){
            case '%': PUT("%"); break;
            case 'd': case 'i': { spec[sl-1]='d'; char s2[40]; snprintf(s2,40,"%.*s",sl-1,spec); strcat(s2,"d"); snprintf(tmp,512,s2,(int)ld32(ap)); ap+=4; PUT(tmp); break; }
            case 'u': case 'x': case 'X': case 'o': snprintf(tmp,512,spec,ld32(ap)); ap+=4; PUT(tmp); break;
            case 'c': snprintf(tmp,512,spec,(int)ld32(ap)); ap+=4; PUT(tmp); break;
            case 's': { uint32_t sp=ld32(ap); ap+=4; snprintf(tmp,512,spec,sp?GPTR(sp):"(null)"); PUT(tmp); break; }
            case 'p': snprintf(tmp,512,"0x%x",ld32(ap)); ap+=4; PUT(tmp); break;
            case 'f': case 'g': case 'e': case 'G': case 'E': snprintf(tmp,512,spec,ldd(ap)); ap+=8; PUT(tmp); break;
            default: PUT(spec);
        }
    }
    if(cap) out[n<cap?n:cap-1]=0; return (int)n;
}
S(_sprintf){ RET32(c, gformat(GPTR(A(0)),1u<<20,A(1),c->r[4]+12)); }
S(___sprintf_chk){ RET32(c, gformat(GPTR(A(0)),A(2)?A(2):1u<<20,A(3),c->r[4]+20)); }
S(_snprintf){ RET32(c, gformat(GPTR(A(0)),A(1),A(2),c->r[4]+16)); }
S(_fprintf){ char b[4096]; int n=gformat(b,sizeof b,A(1),c->r[4]+12); FILE*f=hf(A(0)); if(f) fputs(b,f); RET32(c,n); }
S(_fputs_UNIX2003){ FILE*f=hf(A(1)); RET32(c, f?fputs(GPTR(A(0)),f):-1); }

/* ---- stdio ---- */
S(_fopen_UNIX2003){ FILE *f=fopen(GPTR(A(0)),GPTR(A(1))); if(getenv("TIG_TRACE_EXC")) fprintf(stderr,"[fopen] %s (%s) -> %s\n",GPTR(A(0)),GPTR(A(1)),f?"ok":"FAILED"); RET32(c, rt_ftok(f)); }
S(_fclose){ FILE*f=hf(A(0)); if(f){ int r=fclose(f); files[A(0)]=0; RET32(c,r);} else RET32(c,-1); }
S(_fread){ FILE*f=hf(A(3)); RET32(c, f?fread(GPTR(A(0)),A(1),A(2),f):0); }
S(_fwrite_UNIX2003){ FILE*f=hf(A(3)); RET32(c, f?fwrite(GPTR(A(0)),A(1),A(2),f):0); }
S(_fseek){ FILE*f=hf(A(0)); RET32(c, f?fseek(f,(int32_t)A(1),(int)A(2)):-1); }
S(_fseeko){ FILE*f=hf(A(0)); int64_t off=(int64_t)(((uint64_t)A(2)<<32)|A(1)); RET32(c, f?fseeko(f,off,(int)A(3)):-1); }
S(_ftell){ FILE*f=hf(A(0)); RET32(c, f?(uint32_t)ftell(f):(uint32_t)-1); }
S(_ftello){ FILE*f=hf(A(0)); int64_t r=f?ftello(f):-1; c->r[0]=(uint32_t)r; c->r[2]=(uint32_t)((uint64_t)r>>32); }
S(_feof){ FILE*f=hf(A(0)); RET32(c, f?feof(f):1); }
S(_fgetc){ FILE*f=hf(A(0)); RET32(c, f?fgetc(f):-1); }
S(_ungetc){ FILE*f=hf(A(1)); RET32(c, f?ungetc((int)A(0),f):-1); }
S(_fgets){ FILE*f=hf(A(2)); char*r=f?fgets(GPTR(A(0)),(int)A(1),f):0; RET32(c, r?A(0):0); }
S(_fflush){ FILE*f=A(0)?hf(A(0)):0; RET32(c, fflush(f)); }

/* ---- pthreads: guest threads run lifted code on their own CPU + guest stack ---- */
typedef struct { uint32_t fn,arg; uint32_t ret; pthread_t th; int used; } GThread;
static GThread gth[64];
static void *thread_main(void *p){
    GThread *t=p; CPU cpu; memset(&cpu,0,sizeof cpu);
    uint32_t stk=gmalloc(1<<20); cpu.r[4]=stk+(1<<20)-64;
    uint32_t a[1]={t->arg}; t->ret=guest_invoke(&cpu,t->fn,1,a); return 0;
}
S(_pthread_create){
    int i; for(i=1;i<64&&gth[i].used;i++); if(i==64){ RET32(c,11); return; }
    gth[i].used=1; gth[i].fn=A(2); gth[i].arg=A(3); pthread_create(&gth[i].th,0,thread_main,&gth[i]);
    st32(A(0),i); RET32(c,0);
}
S(_pthread_join_UNIX2003){ uint32_t i=A(0); if(i&&i<64&&gth[i].used){ pthread_join(gth[i].th,0); gth[i].used=0; if(A(1)) st32(A(1),gth[i].ret);} RET32(c,0); }
/* mutexes keyed by guest address */
static struct { uint32_t addr; pthread_mutex_t m; } mtx[512]; static int nmtx; static pthread_mutex_t mtx_mu=PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t *getm(uint32_t a){ pthread_mutex_lock(&mtx_mu); int i; for(i=0;i<nmtx;i++) if(mtx[i].addr==a) break;
    if(i==nmtx){ mtx[i].addr=a; pthread_mutexattr_t at; pthread_mutexattr_init(&at); pthread_mutexattr_settype(&at,PTHREAD_MUTEX_RECURSIVE); pthread_mutex_init(&mtx[i].m,&at); nmtx++; }
    pthread_mutex_unlock(&mtx_mu); return &mtx[i].m; }
S(_pthread_mutex_init){ getm(A(0)); RET32(c,0); }
S(_pthread_mutex_destroy){ RET32(c,0); }
S(_pthread_mutex_lock){ pthread_mutex_lock(getm(A(0))); RET32(c,0); }
S(_pthread_mutex_unlock){ pthread_mutex_unlock(getm(A(0))); RET32(c,0); }
S(_pthread_mutexattr_init){ RET32(c,0); }
S(_pthread_mutexattr_destroy_UNIX2003){ RET32(c,0); }
S(_pthread_mutexattr_settype){ RET32(c,0); }

/* ---- bundle/resource lookup (CoreFoundation/Carbon calls the game uses to find res/) ----
   Implemented portably: the resource directory comes from $TIG_RESOURCES, i.e. the Contents/Resources
   folder of the user's own copy of the game. Guest CF objects are opaque integer tokens. */
extern const char *rt_resources_dir;
S(_CFBundleGetMainBundle){ RET32(c, 0xC0DE0001u); }
S(_CFBundleCopyResourcesDirectoryURL){ RET32(c, 0xC0DE0002u); }
S(_CFURLGetFileSystemRepresentation){
    /* (url, resolveAgainstBase, buffer, maxBufLen) */
    uint32_t buf=A(2), n=A(3); const char *p=rt_resources_dir;
    if(strlen(p)+1>n){ RET32(c,0); return; } strcpy(GPTR(buf),p); RET32(c,1);
}
S(_CFRelease){ }

void rt_fclose(uint32_t tok){ if (tok && tok < 256 && files[tok]) { fclose(files[tok]); files[tok] = 0; } }
