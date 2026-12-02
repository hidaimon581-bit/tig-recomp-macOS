#pragma once
#include "guest.h"
#include <stdint.h>
#include <stdio.h>
static inline uint32_t ld32_h(const uint8_t *p){ uint32_t v; memcpy(&v,p,4); return v; }
uint32_t gmalloc(uint32_t n); void gfree(uint32_t p); uint32_t grealloc(uint32_t p,uint32_t n); uint32_t gsize(uint32_t p);
uint32_t gstrdup_host(const char *s);
uint32_t rt_resolve(const char *name);
uint32_t rt_data_symbol(const char *name);     /* shims_cxx.c: known data objects, else 0 */
uint32_t rt_synth(const char *name, GuestFnPtr shim);
FILE *rt_file(uint32_t tok); uint32_t rt_ftok(FILE *f);
uint32_t guest_invoke(CPU *c, uint32_t fn, int nargs, const uint32_t *args);
int  rt_boot(const char *binpath, CPU *c, uint32_t *main_addr);
void rt_coverage(void); void rt_set_trace(int on);
#define GPTR(a) ((char*)(G+(a)))

uint32_t rt_htok(void *p); void *rt_hptr(uint32_t tok);          /* host pointer <-> 32-bit guest token */
uint8_t *png_decode_rgba(const char *path, int *w, int *h);       /* png.c: 8-bit PNG -> malloc'd RGBA */
extern int rt_headless;                                            /* no window/audio device: run the game logic only */
