/* OpenGL 1.x immediate-mode emulation for the 26 GL calls the game imports.
   Matrix stacks, current color/texcoord, blend/texture enables and a texture table live here; draws are
   transformed on the CPU to NDC and recorded as triangle batches for gpu_*(). */
#define _GNU_SOURCE
#include "rt.h"
#include "gpu.h"
#include <stdlib.h>
#include <math.h>

#define GL_TEXTURE_2D 0x0DE1
#define GL_BLEND      0x0BE2
#define GL_MODELVIEW  0x1700
#define GL_PROJECTION 0x1701
#define GL_QUADS 7
#define GL_TRIANGLES 4
#define GL_TRIANGLE_STRIP 5
#define GL_TRIANGLE_FAN 6
#define GL_LINES 1
#define GL_LINE_STRIP 3
#define GL_NEAREST 0x2600
#define GL_LINEAR 0x2601
#define GL_CLAMP_TO_EDGE 0x812F
#define GL_CLAMP 0x2900
#define GL_COLOR_BUFFER_BIT 0x4000

typedef struct { float m[16]; } Mat;                    /* column-major, as GL */
typedef struct { int w, h, linear, clamp; int used; } Tex;
static struct {
    Mat mv[32], pr[32]; int mvn, prn, mode;
    float color[4], tc[2]; int in_begin, prim;
    int tex_on, blend_on, bsrc, bdst; uint32_t bound; Tex tex[4096]; uint32_t next_tex;
    int vp[4]; float clear[4];
    GVert *verts; uint32_t nv, cap; GCmd *cmds; uint32_t nc, ccap;
    GVert *poly; int np, pcap;                           /* vertices of the current glBegin/glEnd */
    int inited;
} G1;

static void ident(Mat *m){ memset(m,0,sizeof *m); m->m[0]=m->m[5]=m->m[10]=m->m[15]=1; }
static void mul(Mat *r, const Mat *a, const Mat *b){      /* r = a * b */
    Mat t; for (int c=0;c<4;c++) for (int rr=0;rr<4;rr++){ float s=0; for(int k=0;k<4;k++) s+=a->m[k*4+rr]*b->m[c*4+k]; t.m[c*4+rr]=s; } *r=t;
}
static Mat *cur(void){ return G1.mode==GL_PROJECTION ? &G1.pr[G1.prn] : &G1.mv[G1.mvn]; }
static void init(void){
    if (G1.inited) return; G1.inited=1; ident(&G1.mv[0]); ident(&G1.pr[0]);
    G1.mode=GL_MODELVIEW; G1.color[0]=G1.color[1]=G1.color[2]=G1.color[3]=1; G1.bsrc=1; G1.bdst=0; G1.next_tex=1; G1.vp[2]=G1.vp[3]=1;
}
static GCmd *newcmd(void){ if (G1.nc==G1.ccap){ G1.ccap=G1.ccap?G1.ccap*2:256; G1.cmds=realloc(G1.cmds,G1.ccap*sizeof(GCmd)); } GCmd *c=&G1.cmds[G1.nc++]; memset(c,0,sizeof *c); return c; }
static void pushv(const GVert *v){ if (G1.nv==G1.cap){ G1.cap=G1.cap?G1.cap*2:65536; G1.verts=realloc(G1.verts,G1.cap*sizeof(GVert)); } G1.verts[G1.nv++]=*v; }

/* ---- test/inspection hooks ---- */
void gl1_reset_frame(void){ G1.nv=0; G1.nc=0; }
void gl1_peek(const GVert **v, uint32_t *nv, const GCmd **c, uint32_t *nc){ *v=G1.verts; *nv=G1.nv; *c=G1.cmds; *nc=G1.nc; }

void gl1_swap(void){
    GFrame f = { G1.verts, G1.nv, G1.cmds, G1.nc };
    gpu_present(&f); G1.nv = 0; G1.nc = 0;
}

static void emit_draw(void){
    int n=G1.np; if (n<3) return; GVert *p=G1.poly; uint32_t first=G1.nv;
    switch (G1.prim){
    case GL_QUADS: for (int i=0;i+3<n;i+=4){ pushv(&p[i]);pushv(&p[i+1]);pushv(&p[i+2]); pushv(&p[i]);pushv(&p[i+2]);pushv(&p[i+3]); } break;
    case GL_TRIANGLES: for (int i=0;i+2<n;i+=3){ pushv(&p[i]);pushv(&p[i+1]);pushv(&p[i+2]); } break;
    case GL_TRIANGLE_STRIP: for (int i=0;i+2<n;i++){ if(i&1){pushv(&p[i+1]);pushv(&p[i]);pushv(&p[i+2]);} else {pushv(&p[i]);pushv(&p[i+1]);pushv(&p[i+2]);} } break;
    case GL_TRIANGLE_FAN: for (int i=1;i+1<n;i++){ pushv(&p[0]);pushv(&p[i]);pushv(&p[i+1]); } break;
    default: return;                                       /* lines/points are not used by this game */
    }
    uint32_t cnt=G1.nv-first; if(!cnt) return;
    GCmd *last = G1.nc ? &G1.cmds[G1.nc-1] : 0;
    uint32_t tex = G1.tex_on ? G1.bound : 0; Tex *t = tex ? &G1.tex[tex&4095] : 0;
    int lin = t ? t->linear : 0, clp = t ? t->clamp : 0;
    if (last && !last->kind && last->tex==tex && last->blend==G1.blend_on && last->src==G1.bsrc && last->dst==G1.bdst &&
        last->linear==lin && last->clamp==clp && !memcmp(last->vp,G1.vp,sizeof G1.vp) && last->first+last->count==first) { last->count+=cnt; return; }
    GCmd *c=newcmd(); c->kind=0; c->first=first; c->count=cnt; c->tex=tex; c->blend=G1.blend_on; c->src=G1.bsrc; c->dst=G1.bdst;
    c->linear=lin; c->clamp=clp; memcpy(c->vp,G1.vp,sizeof G1.vp);
}

#define S(name) void shim##name(CPU *c)
#define A(n) ARG32(c,n)
S(_glMatrixMode){ init(); G1.mode=A(0); }
S(_glLoadIdentity){ init(); ident(cur()); }
S(_glPushMatrix){ init(); if(G1.mode==GL_PROJECTION){ if(G1.prn<31){ G1.pr[G1.prn+1]=G1.pr[G1.prn]; G1.prn++; } } else if(G1.mvn<31){ G1.mv[G1.mvn+1]=G1.mv[G1.mvn]; G1.mvn++; } }
S(_glPopMatrix){ init(); if(G1.mode==GL_PROJECTION){ if(G1.prn) G1.prn--; } else if(G1.mvn) G1.mvn--; }
S(_glOrtho){
    init(); double l=ARGD(c,0),r=ARGD(c,2),b=ARGD(c,4),t=ARGD(c,6),n=ARGD(c,8),f=ARGD(c,10);
    Mat o; ident(&o); o.m[0]=(float)(2/(r-l)); o.m[5]=(float)(2/(t-b)); o.m[10]=(float)(-2/(f-n));
    o.m[12]=(float)(-(r+l)/(r-l)); o.m[13]=(float)(-(t+b)/(t-b)); o.m[14]=(float)(-(f+n)/(f-n)); mul(cur(),cur(),&o);
}
S(_glTranslatef){ init(); Mat t; ident(&t); t.m[12]=ARGF(c,0); t.m[13]=ARGF(c,1); t.m[14]=ARGF(c,2); mul(cur(),cur(),&t); }
S(_glScalef){ init(); Mat s; ident(&s); s.m[0]=ARGF(c,0); s.m[5]=ARGF(c,1); s.m[10]=ARGF(c,2); mul(cur(),cur(),&s); }
S(_glRotatef){
    init(); float a=ARGF(c,0)*(float)M_PI/180, x=ARGF(c,1), y=ARGF(c,2), z=ARGF(c,3), len=sqrtf(x*x+y*y+z*z);
    if (len==0) return; x/=len; y/=len; z/=len; float cs=cosf(a), sn=sinf(a), ic=1-cs; Mat r; ident(&r);
    r.m[0]=x*x*ic+cs;   r.m[4]=x*y*ic-z*sn; r.m[8]=x*z*ic+y*sn;
    r.m[1]=y*x*ic+z*sn; r.m[5]=y*y*ic+cs;   r.m[9]=y*z*ic-x*sn;
    r.m[2]=x*z*ic-y*sn; r.m[6]=y*z*ic+x*sn; r.m[10]=z*z*ic+cs; mul(cur(),cur(),&r);
}
S(_glColor4f){ init(); for(int i=0;i<4;i++) G1.color[i]=ARGF(c,i); }
S(_glColor4ub){ init(); for(int i=0;i<4;i++) G1.color[i]=(A(i)&0xff)/255.0f; }
S(_glTexCoord2f){ init(); G1.tc[0]=ARGF(c,0); G1.tc[1]=ARGF(c,1); }
S(_glShadeModel){ }
S(_glEnable){ init(); if(A(0)==GL_TEXTURE_2D) G1.tex_on=1; else if(A(0)==GL_BLEND) G1.blend_on=1; }
S(_glDisable){ init(); if(A(0)==GL_TEXTURE_2D) G1.tex_on=0; else if(A(0)==GL_BLEND) G1.blend_on=0; }
S(_glBlendFunc){ init(); G1.bsrc=A(0); G1.bdst=A(1); }
S(_glViewport){ init(); for(int i=0;i<4;i++) G1.vp[i]=(int)A(i); }
S(_glClearColor){ init(); for(int i=0;i<4;i++) G1.clear[i]=ARGF(c,i); }
S(_glClear){
    init(); if(!(A(0)&GL_COLOR_BUFFER_BIT)) return;
    GCmd *k=newcmd(); k->kind=1; memcpy(k->clear,G1.clear,sizeof G1.clear); memcpy(k->vp,G1.vp,sizeof G1.vp);
}
S(_glBegin){ init(); G1.in_begin=1; G1.prim=A(0); G1.np=0; }
S(_glEnd){ init(); if(G1.in_begin) emit_draw(); G1.in_begin=0; G1.np=0; }
S(_glVertex3f){
    init(); if(!G1.in_begin) return;
    float v[4]={ARGF(c,0),ARGF(c,1),ARGF(c,2),1}, e[4], q[4]; Mat *mv=&G1.mv[G1.mvn], *pr=&G1.pr[G1.prn];
    for(int r=0;r<4;r++) e[r]=mv->m[r]*v[0]+mv->m[4+r]*v[1]+mv->m[8+r]*v[2]+mv->m[12+r]*v[3];
    for(int r=0;r<4;r++) q[r]=pr->m[r]*e[0]+pr->m[4+r]*e[1]+pr->m[8+r]*e[2]+pr->m[12+r]*e[3];
    float iw = q[3]!=0 ? 1/q[3] : 1;
    GVert g={ q[0]*iw, q[1]*iw, q[2]*iw, G1.tc[0], G1.tc[1],
              (uint8_t)(fminf(fmaxf(G1.color[0],0),1)*255+.5f), (uint8_t)(fminf(fmaxf(G1.color[1],0),1)*255+.5f),
              (uint8_t)(fminf(fmaxf(G1.color[2],0),1)*255+.5f), (uint8_t)(fminf(fmaxf(G1.color[3],0),1)*255+.5f) };
    if (G1.np==G1.pcap){ G1.pcap=G1.pcap?G1.pcap*2:1024; G1.poly=realloc(G1.poly,G1.pcap*sizeof(GVert)); } G1.poly[G1.np++]=g;
}
S(_glGenTextures){ init(); for(uint32_t i=0;i<A(0);i++){ uint32_t id=G1.next_tex++; st32(A(1)+4*i,id); G1.tex[id&4095].used=1; } }
S(_glDeleteTextures){ init(); for(uint32_t i=0;i<A(0);i++){ uint32_t id=ld32(A(1)+4*i); if(id){ memset(&G1.tex[id&4095],0,sizeof(Tex)); gpu_texture_delete(id);} } }
S(_glBindTexture){ init(); G1.bound=A(1); }
S(_glTexParameteri){
    init(); if(!G1.bound) return; Tex *t=&G1.tex[G1.bound&4095]; uint32_t pn=A(1), v=A(2);
    if(pn==0x2800) t->linear=(v==GL_LINEAR);                      /* GL_TEXTURE_MAG_FILTER */
    else if(pn==0x2801) t->linear=t->linear||(v==GL_LINEAR||v==0x2703||v==0x2701);   /* MIN filter */
    else if(pn==0x2802||pn==0x2803) t->clamp=(v==GL_CLAMP_TO_EDGE||v==GL_CLAMP);
}
S(_glTexImage2D){                               /* (target, level, internalfmt, w, h, border, format, type, pixels) */
    init(); if(!G1.bound||A(1)!=0) return;
    int w=(int)A(3), h=(int)A(4); uint32_t fmt=A(6), px=A(8); Tex *t=&G1.tex[G1.bound&4095]; t->w=w; t->h=h;
    uint8_t *rgba=calloc((size_t)w*h,4); int bpp = fmt==0x1908||fmt==0x80E1?4: fmt==0x1907?3: fmt==0x1909?1: fmt==0x1906?1: fmt==0x190A?2:4;
    if(px) for(int i=0;i<w*h;i++){ const uint8_t *s=G+px+(size_t)i*bpp; uint8_t *d=rgba+4*i;
        switch(fmt){ case 0x1908:d[0]=s[0];d[1]=s[1];d[2]=s[2];d[3]=s[3];break; case 0x80E1:d[0]=s[2];d[1]=s[1];d[2]=s[0];d[3]=s[3];break;
            case 0x1907:d[0]=s[0];d[1]=s[1];d[2]=s[2];d[3]=255;break; case 0x1909:d[0]=d[1]=d[2]=s[0];d[3]=255;break;
            case 0x1906:d[0]=d[1]=d[2]=255;d[3]=s[0];break; case 0x190A:d[0]=d[1]=d[2]=s[0];d[3]=s[1];break; default:memcpy(d,s,4);} }
    gpu_texture(G1.bound,w,h,rgba); free(rgba);
}
