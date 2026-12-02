/* Minimal PNG decoder (8-bit, non-interlaced; gray/RGB/palette/gray+alpha/RGBA -> RGBA8) using zlib. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <zlib.h>
static uint32_t be32(const uint8_t *p){ return (uint32_t)p[0]<<24|p[1]<<16|p[2]<<8|p[3]; }
static int paeth(int a,int b,int c){ int p=a+b-c,pa=abs(p-a),pb=abs(p-b),pc=abs(p-c); return (pa<=pb&&pa<=pc)?a:(pb<=pc?b:c); }
uint8_t *png_decode_rgba(const char *path, int *ow, int *oh){
    FILE *f=fopen(path,"rb"); if(!f) return 0;
    fseek(f,0,SEEK_END); long n=ftell(f); fseek(f,0,SEEK_SET);
    uint8_t *d=malloc(n); if(fread(d,1,n,f)!=(size_t)n){ fclose(f); free(d); return 0; } fclose(f);
    if(n<33||memcmp(d,"\x89PNG\r\n\x1a\n",8)){ free(d); return 0; }
    uint32_t w=0,h=0; int bd=0,ct=0,il=0; uint8_t pal[256*4]; int npal=0; memset(pal,255,sizeof pal);
    uint8_t *idat=0; size_t nidat=0;
    for(long p=8;p+12<=n;){
        uint32_t len=be32(d+p); const uint8_t *t=d+p+4,*b=d+p+8; if(p+12+(long)len>n) break;
        if(!memcmp(t,"IHDR",4)){ w=be32(b); h=be32(b+4); bd=b[8]; ct=b[9]; il=b[12]; }
        else if(!memcmp(t,"PLTE",4)){ npal=len/3; for(int i=0;i<npal&&i<256;i++){ pal[4*i]=b[3*i]; pal[4*i+1]=b[3*i+1]; pal[4*i+2]=b[3*i+2]; } }
        else if(!memcmp(t,"tRNS",4)&&ct==3){ for(uint32_t i=0;i<len&&i<256;i++) pal[4*i+3]=b[i]; }
        else if(!memcmp(t,"IDAT",4)){ idat=realloc(idat,nidat+len); memcpy(idat+nidat,b,len); nidat+=len; }
        else if(!memcmp(t,"IEND",4)) break;
        p+=12+len;
    }
    free(d);
    int ch = ct==0?1: ct==2?3: ct==3?1: ct==4?2: ct==6?4:0;
    if(!w||!h||bd!=8||il||!ch||!idat){ free(idat); return 0; }
    size_t stride=(size_t)w*ch, rawn=(stride+1)*h; uint8_t *raw=malloc(rawn); uLongf dl=rawn;
    if(uncompress(raw,&dl,idat,nidat)!=Z_OK||dl<rawn){ free(idat); free(raw); return 0; }
    free(idat);
    for(uint32_t y=0;y<h;y++){                       /* unfilter in place */
        uint8_t *row=raw+y*(stride+1)+1, *up=y?raw+(y-1)*(stride+1)+1:0; int ft=row[-1];
        for(size_t i=0;i<stride;i++){
            int a=i>=(size_t)ch?row[i-ch]:0, b=up?up[i]:0, c=(up&&i>=(size_t)ch)?up[i-ch]:0, x=row[i];
            switch(ft){ case 1:x+=a;break; case 2:x+=b;break; case 3:x+=(a+b)/2;break; case 4:x+=paeth(a,b,c);break; }
            row[i]=(uint8_t)x;
        }
    }
    uint8_t *out=malloc((size_t)w*h*4);
    for(uint32_t y=0;y<h;y++){ const uint8_t *r=raw+y*(stride+1)+1; uint8_t *o=out+(size_t)y*w*4;
        for(uint32_t x=0;x<w;x++,o+=4){
            switch(ct){ case 6:o[0]=r[4*x];o[1]=r[4*x+1];o[2]=r[4*x+2];o[3]=r[4*x+3];break;
                case 2:o[0]=r[3*x];o[1]=r[3*x+1];o[2]=r[3*x+2];o[3]=255;break;
                case 0:o[0]=o[1]=o[2]=r[x];o[3]=255;break;
                case 4:o[0]=o[1]=o[2]=r[2*x];o[3]=r[2*x+1];break;
                case 3:memcpy(o,pal+4*r[x],4);break; } } }
    free(raw); *ow=w; *oh=h; return out;
}
