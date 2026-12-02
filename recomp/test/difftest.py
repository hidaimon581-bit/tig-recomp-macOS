"""Differential test: lifted C vs. real x86 hardware, for ALU/shift/mul/mov-extend forms."""
import sys, re, subprocess, collections
src = open('lift.py').read().split('# ---------------------------------------------------------------- emit')[0]
sys.argv = ['lift.py', '/home/claude/w/TheImpossibleGame.app/Contents/MacOS/TheImpossibleGame', '/tmp/dt_gen']
import io, contextlib
with contextlib.redirect_stdout(io.StringIO()):
    exec(compile(src, 'lift', 'exec'))
nxt[0x7000] = 0x7001

forms = []
for sz, a, b in [(32,'eax','ebx'),(16,'ax','bx'),(8,'al','bl')]:
    for op in ['add','sub','adc','sbb','and','or','xor','cmp','test']: forms.append((op, '%s,%s' % (a, b), sz))
    for op in ['inc','dec','neg','not']: forms.append((op, a, sz))
    for op in ['shl','shr','sar','rol','ror']:
        for cnt in ('cl', '0x1', '0x3'): forms.append((op, '%s,%s' % (a, cnt), sz))
forms += [('imul','eax,ebx',32),('imul','eax,ebx,0x7',32),('imul','ebx',32),('mul','ebx',32),('imul','ax,bx',16),
          ('movzx','eax,bl',32),('movsx','eax,bl',32),('movsx','eax,bx',32),('movzx','eax,bx',32),
          ('lea','eax,[ebx+ecx*4+0x10]',32),('bswap','eax',32),('cdq','',32),('cwde','',32),
          ('cmovl','eax,ebx',32),('cmovae','eax,ebx',32),('cmovg','eax,ebx',32),('sete','al',8),('setl','al',8),('seta','al',8),('setbe','al',8)]

out = ['#include "guest.h"','#include <stdio.h>','uint8_t *G;',
 'static const uint32_t V[]={0,1,2,0x7f,0x80,0x81,0xff,0x100,0x7fff,0x8000,0xffff,0x7fffffffu,0x80000000u,0x80000001u,0xffffffffu,0x12345678u,0xdeadbeefu};',
 '#define NV 17',
 'static int total_fail=0;']
names = []
for i, (mn, ops, sz) in enumerate(forms):
    txt = (mn + ' ' + ops).strip()
    stm = ' '.join(lift_insn(0x7000, txt, 0x7000, 0x7001, set(), dict(indirect=False, unimpl=collections.Counter())))
    if 'UNIMPL' in stm: print('UNLIFTED', txt); continue
    cl = ops.endswith(',cl')
    if mn in ('shl','shr','sar'): mask = '(0x1|0x4|0x40|0x80' + ('|0x800' if ops.endswith('0x1') else '') + ')'
    elif mn in ('rol','ror'): mask = '(0x1' + ('|0x800' if ops.endswith('0x1') else '') + ')'
    elif mn in ('imul','mul'): mask = '(0x1|0x800)'
    elif mn in ('not','lea','bswap','cdq','cwde') or mn.startswith(('cmov','set','movz','movs')): mask = '0'
    elif mn in ('inc','dec'): mask = '(0x4|0x40|0x80|0x800)'
    else: mask = '(0x1|0x4|0x40|0x80|0x800)'
    counts = '{0,1,2,5,7}' if sz < 32 else '{0,1,2,5,31}'
    out.append('''
static int t%d(void){
 int fails=0; CPU cpu,*c=&cpu; const uint32_t K[]=%s;
 for(int ia=0;ia<NV;ia++)for(int ib=0;ib<NV;ib++)for(int f0=0;f0<2;f0++)for(int k=0;k<%d;k++){
  uint32_t A=V[ia],B=V[ib],D=0x0badf00du,C=%s;
  uint32_t eax=A,ebx=B,ecx=C,edx=D; uint64_t fi=2|f0,fo;
  __asm__ volatile("push %%[fi]\\n popfq\\n %s\\n pushfq\\n pop %%[fo]":"+a"(eax),"+b"(ebx),"+c"(ecx),"+d"(edx),[fo]"=r"(fo):[fi]"r"(fi):"cc","memory");
  memset(&cpu,0,sizeof cpu); cpu.r[0]=A;cpu.r[3]=B;cpu.r[1]=C;cpu.r[2]=D;
  uint32_t CF=f0,ZF=0,SF=0,OF=0,PF=0;
  %s
  uint32_t hf=(CF?1:0)|(PF?4:0)|(ZF?0x40:0)|(SF?0x80:0)|(OF?0x800:0);
  if(cpu.r[0]!=eax||cpu.r[3]!=ebx||cpu.r[1]!=ecx||cpu.r[2]!=edx||((hf^(uint32_t)fo)&%s)){
    if(fails++<3)printf("  FAIL %%-22s A=%%08x B=%%08x C=%%u cf0=%%d  hw eax=%%08x edx=%%08x fl=%%03x | lift eax=%%08x edx=%%08x fl=%%03x\\n","%s",A,B,C,f0,eax,edx,(unsigned)(fo&0x8d5),cpu.r[0],cpu.r[2],hf);
  }
 }
 return fails;
}''' % (i, counts, 5 if cl else 1, 'K[k]' if cl else 'B', txt, stm, mask, txt))
    names.append((i, txt))
out.append('int main(void){int bad=0;')
for i, txt in names: out.append(' {int f=t%d(); if(f){printf("%%s: %%d mismatches\\n","%s",f);bad++;}}' % (i, txt))
out.append(' printf("%%d forms tested, %%d with mismatches\\n",%d,bad);return bad!=0;}' % len(names))
open('/tmp/dt.c', 'w').write('\n'.join(out))
print(len(names), 'forms generated')
