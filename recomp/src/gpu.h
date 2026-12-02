#pragma once
/* Backend-neutral draw interface: the GL1 emulation (gl1.c) records a frame as a list of commands on
   already-transformed (NDC) vertices; a backend (Metal on macOS, null for headless) replays them. */
#include <stdint.h>
typedef struct { float x, y, z, u, v; uint8_t r, g, b, a; } GVert;          /* 24 bytes */
typedef struct {
    int      kind;                       /* 0 = draw triangles, 1 = clear */
    uint32_t first, count;               /* draw: range in the frame's vertex array */
    uint32_t tex;                        /* 0 = untextured */
    int      blend, src, dst;            /* blend enable + GL factor enums */
    int      linear, clamp;              /* sampler state of the bound texture */
    int      vp[4];                      /* viewport x,y,w,h (GL origin bottom-left) */
    float    clear[4];                   /* clear: r,g,b,a */
} GCmd;
typedef struct { const GVert *verts; uint32_t nverts; const GCmd *cmds; uint32_t ncmds; } GFrame;

int  gpu_init(void *native_layer, int w, int h);        /* native_layer: CAMetalLayer* (NULL in headless) */
void gpu_texture(uint32_t tid, int w, int h, const uint8_t *rgba);
void gpu_texture_delete(uint32_t tid);
void gpu_present(const GFrame *f);
void gpu_stats(unsigned *frames, unsigned *verts, unsigned *draws, unsigned *textures);
