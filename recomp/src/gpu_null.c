/* Headless GPU backend. Counts what would be drawn; with TIG_DUMP_FRAMES="10,200,..." it also rasterizes those
   frames in software (textured/blended triangles, same math the Metal backend performs) and writes /tmp/tig_frame_N.ppm,
   which lets the full pipeline (lifted game -> GL1 emulation -> pixels) be checked without a GPU. */
#include "gpu.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
typedef struct { int w, h; uint8_t *px; } Tx;
static Tx txs[4096];
static unsigned frames, verts, draws, textures;
static int fbw = 1280, fbh = 800; static int dump[64], ndump;

int gpu_init(void *l, int w, int h){
    (void)l; fbw = w; fbh = h; const char *e = getenv("TIG_DUMP_FRAMES");
    for (; e && *e && ndump < 64; ) { dump[ndump++] = atoi(e); while (*e && *e != ',') e++; if (*e) e++; }
    return 0;
}
void gpu_texture(uint32_t id, int w, int h, const uint8_t *rgba){
    Tx *t = &txs[id & 4095]; if (!t->px) textures++; free(t->px);
    t->w = w; t->h = h; t->px = malloc((size_t)w * h * 4); memcpy(t->px, rgba, (size_t)w * h * 4);
}
void gpu_texture_delete(uint32_t id){ Tx *t = &txs[id & 4095]; if (t->px) { free(t->px); t->px = 0; if (textures) textures--; } }

static float fac(int f, const float *s, const float *d, int alpha_chan){      /* blend factor for channel ch (alpha_chan: 3) */
    switch (f) { case 0: return 0; case 1: return 1; case 0x302: return s[3]; case 0x303: return 1 - s[3];
                 case 0x304: return d[3]; case 0x305: return 1 - d[3]; case 0x300: return s[alpha_chan]; case 0x301: return 1 - s[alpha_chan];
                 case 0x306: return d[alpha_chan]; case 0x307: return 1 - d[alpha_chan]; default: return 1; }
}
static void raster(uint8_t *fb, const GVert *v, const GCmd *c){
    for (uint32_t i = c->first; i + 2 < c->first + c->count; i += 3) {
        float px[3], py[3]; for (int k = 0; k < 3; k++) { px[k] = c->vp[0] + (v[i+k].x * .5f + .5f) * c->vp[2]; py[k] = fbh - (c->vp[1] + (v[i+k].y * .5f + .5f) * c->vp[3]); }
        float area = (px[1]-px[0])*(py[2]-py[0]) - (px[2]-px[0])*(py[1]-py[0]); if (fabsf(area) < 1e-9f) continue;
        int x0 = (int)floorf(fminf(px[0], fminf(px[1], px[2]))), x1 = (int)ceilf(fmaxf(px[0], fmaxf(px[1], px[2])));
        int y0 = (int)floorf(fminf(py[0], fminf(py[1], py[2]))), y1 = (int)ceilf(fmaxf(py[0], fmaxf(py[1], py[2])));
        if (x0 < 0) x0 = 0; if (y0 < 0) y0 = 0; if (x1 > fbw) x1 = fbw; if (y1 > fbh) y1 = fbh;
        Tx *t = c->tex ? &txs[c->tex & 4095] : 0; if (t && !t->px) t = 0;
        for (int y = y0; y < y1; y++) for (int x = x0; x < x1; x++) {
            float sx = x + .5f, sy = y + .5f;
            float w0 = ((px[1]-sx)*(py[2]-sy) - (px[2]-sx)*(py[1]-sy)) / area, w1 = ((px[2]-sx)*(py[0]-sy) - (px[0]-sx)*(py[2]-sy)) / area, w2 = 1 - w0 - w1;
            if (w0 < 0 || w1 < 0 || w2 < 0) continue;
            float col[4] = { (w0*v[i].r + w1*v[i+1].r + w2*v[i+2].r) / 255, (w0*v[i].g + w1*v[i+1].g + w2*v[i+2].g) / 255,
                             (w0*v[i].b + w1*v[i+1].b + w2*v[i+2].b) / 255, (w0*v[i].a + w1*v[i+1].a + w2*v[i+2].a) / 255 };
            if (t) {
                float u = w0*v[i].u + w1*v[i+1].u + w2*v[i+2].u, vv = w0*v[i].v + w1*v[i+1].v + w2*v[i+2].v;
                if (c->clamp) { u = fminf(fmaxf(u, 0), 1); vv = fminf(fmaxf(vv, 0), 1); } else { u -= floorf(u); vv -= floorf(vv); }
                int tx = (int)(u * t->w), ty = (int)(vv * t->h); if (tx >= t->w) tx = t->w - 1; if (ty >= t->h) ty = t->h - 1;
                const uint8_t *s = t->px + ((size_t)ty * t->w + tx) * 4; for (int k = 0; k < 4; k++) col[k] *= s[k] / 255.f;
            }
            uint8_t *d = fb + ((size_t)y * fbw + x) * 4; float dst[4] = { d[0]/255.f, d[1]/255.f, d[2]/255.f, d[3]/255.f };
            for (int k = 0; k < 3; k++) { float o = c->blend ? col[k]*fac(c->src, col, dst, k) + dst[k]*fac(c->dst, col, dst, k) : col[k]; d[k] = (uint8_t)(fminf(fmaxf(o, 0), 1) * 255 + .5f); }
            d[3] = 255;
        }
    }
}
void gpu_present(const GFrame *f){
    frames++; verts += f->nverts; for (uint32_t i = 0; i < f->ncmds; i++) if (!f->cmds[i].kind) draws++;
    int want = 0; for (int i = 0; i < ndump; i++) if (dump[i] == (int)frames) want = 1;
    if (!want) return;
    uint8_t *fb = calloc((size_t)fbw * fbh, 4);
    for (uint32_t i = 0; i < f->ncmds; i++) {
        const GCmd *c = &f->cmds[i];
        if (c->kind == 1) for (int p = 0; p < fbw * fbh; p++) { fb[4*p] = (uint8_t)(c->clear[0]*255+.5f); fb[4*p+1] = (uint8_t)(c->clear[1]*255+.5f); fb[4*p+2] = (uint8_t)(c->clear[2]*255+.5f); fb[4*p+3] = 255; }
        else raster(fb, f->verts, c);
    }
    char name[64]; snprintf(name, sizeof name, "/tmp/tig_frame_%u.ppm", frames); FILE *o = fopen(name, "wb");
    fprintf(o, "P6\n%d %d\n255\n", fbw, fbh); for (int p = 0; p < fbw * fbh; p++) fwrite(fb + 4*p, 1, 3, o); fclose(o); free(fb);
    fprintf(stderr, "[gpu] wrote %s (%u verts, %u cmds)\n", name, f->nverts, f->ncmds);
}
void gpu_stats(unsigned *a, unsigned *b, unsigned *c, unsigned *d){ *a = frames; *b = verts; *c = draws; *d = textures; }

/* headless: no UI; TIG_CHOOSE_FOLDER lets tests pick a folder */
int gpu_choose_folder(char *out, int n){ const char *e = getenv("TIG_CHOOSE_FOLDER"); if (!e) return 0; snprintf(out, n, "%s", e); return 1; }
