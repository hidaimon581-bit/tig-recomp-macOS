#include "rt.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "gpu.h"
int main(int argc, char **argv){
    setvbuf(stdout, 0, _IOLBF, 0); setvbuf(stderr, 0, _IOLBF, 0);      /* keep launch.log current even if the game hangs */
    if (argc < 2) { fprintf(stderr,"usage: %s <original i386 TheImpossibleGame binary> [--coverage] [--trace]\n", argv[0]); return 2; }
    int cov=0,tr=0; for(int i=2;i<argc;i++){ if(!strcmp(argv[i],"--coverage")) cov=1; if(!strcmp(argv[i],"--trace")) tr=1; }
    if (cov) { rt_coverage(); return 0; }
    rt_set_trace(tr);
    { extern const char *rt_resources_dir; static char rd[4096]; const char *e=getenv("TIG_RESOURCES");
      if(e) rt_resources_dir=e; else { { char dir[4096]; snprintf(dir,sizeof dir,"%s",argv[1]); char *sl=strrchr(dir,'/'); if(sl) *sl=0; else strcpy(dir,"."); snprintf(rd,sizeof rd,"%s/../Resources",dir); } rt_resources_dir=rd; } }
    CPU cpu; uint32_t entry;
    if (rt_boot(argv[1], &cpu, &entry)) return 1;
    fprintf(stderr,"[rt] guest main at 0x%x; %u lifted functions, %u import stubs, %u static initializers\n", entry, guest_fn_count, guest_stub_count, guest_init_count);
    /* what dyld does before main: run the image's static constructors in order */
    for (unsigned i = 0; i < guest_init_count; i++) {
        guest_invoke(&cpu, guest_init_funcs[i], 0, 0);
        if (cpu.unwind) { fprintf(stderr,"[rt] uncaught C++ exception in static initializer %u\n", i); return 134; }
    }
    /* argv for the game's main(): program name, then everything after the binary path except our own flags
       (the editor's Test button runs:  <game> log level editorcache/test ) */
    uint32_t gargv[64]; int gargc = 0; gargv[gargc++] = gstrdup_host("TheImpossibleGame");
    for (int i = 2; i < argc && gargc < 62; i++) { if (!strcmp(argv[i],"--coverage") || !strcmp(argv[i],"--trace")) continue; gargv[gargc++] = gstrdup_host(argv[i]); }
    uint32_t av = gmalloc(4 * (gargc + 1)); for (int i = 0; i < gargc; i++) st32(av + 4 * i, gargv[i]); st32(av + 4 * gargc, 0);
    uint32_t args[3] = { (uint32_t)gargc, av, 0 };
    uint32_t rc = guest_invoke(&cpu, entry, 3, args);
    if (cpu.unwind) { fprintf(stderr,"[rt] uncaught C++ exception escaped main: std::terminate\n"); return 134; }
    if (getenv("TIG_HEADLESS_FRAMES")) { unsigned f,v,d,t; gpu_stats(&f,&v,&d,&t); fprintf(stderr,"[rt] headless GPU: %u frames presented, %u vertices, %u draw batches, %u live textures\n",f,v,d,t); }
    return (int)rc;
}
