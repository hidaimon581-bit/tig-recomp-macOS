#!/usr/bin/env python3
"""
tig-recomp: static recompiler for the 32-bit i386 Mach-O build of The Impossible Game.

Input : the user's own TheImpossibleGame Mach-O (i386) + `objdump` (GNU, intel syntax, raw binary)
Output: gen/*.c  -- one C function per guest function, operating on a CPU struct and a flat
                    guest address space (see include/guest.h)
        gen/dispatch.c  -- guest address -> lifted function table (for indirect calls)
        gen/imports.c   -- import stub address -> shim function table

No game code or data is embedded in the output other than the translated logic; guest data
segments are loaded at runtime from the user's own binary.
"""
import re, struct, subprocess, sys, os, json, collections

BIN = sys.argv[1]
OUT = sys.argv[2]
os.makedirs(OUT, exist_ok=True)
d = open(BIN, 'rb').read()

# ---------------------------------------------------------------- Mach-O parsing
ncmds = struct.unpack('<I', d[16:20])[0]
segs, secs, symtab, indsym = [], {}, None, None
o = 28
for _ in range(ncmds):
    cmd, cs = struct.unpack('<II', d[o:o+8])
    if cmd == 1:
        name = d[o+8:o+24].rstrip(b'\0').decode()
        vm, vs, fo, fs = struct.unpack('<4I', d[o+24:o+40])
        segs.append((name, vm, vs, fo, fs))
        ns = struct.unpack('<I', d[o+48:o+52])[0]; p = o+56
        for _ in range(ns):
            sn = d[p:p+16].rstrip(b'\0').decode()
            addr, size, off, al, ro, nr, fl, r1, r2 = struct.unpack('<9I', d[p+32:p+68])
            secs[sn] = dict(addr=addr, size=size, off=off, flags=fl, r1=r1, r2=r2)
            p += 68
    elif cmd == 2:
        symtab = struct.unpack('<4I', d[o+8:o+24])
    elif cmd == 0xb:
        indsym = struct.unpack('<2I', d[o+56:o+64])
    o += cs

symoff, nsyms, stroff, _ = symtab
def symname(i):
    strx = struct.unpack('<I', d[symoff+i*12:symoff+i*12+4])[0]
    return d[stroff+strx:d.index(b'\0', stroff+strx)].decode('latin1')

defined = {}  # symbol -> guest addr (defined in this image)
for j in range(nsyms):
    strx, t, sect, desc, val = struct.unpack('<IBBHI', d[symoff+j*12:symoff+j*12+12])
    if sect and not (t & 0xe0):
        defined[symname(j)] = val

def indirect(section, esz):
    s = secs[section]; res = []
    for k in range(s['size'] // esz):
        idx = struct.unpack('<I', d[indsym[0]+(s['r1']+k)*4:indsym[0]+(s['r1']+k)*4+4])[0]
        res.append((s['addr']+k*esz, symname(idx) if idx < 0x40000000 else None))
    return res

def gread(addr, n):
    for name, vm, vs, fo, fs in segs:
        if vm <= addr < vm + fs: return d[fo+addr-vm: fo+addr-vm+min(n, vm+fs-addr)]
    raise ValueError('unmapped 0x%x' % addr)

def _uleb(b, p):
    r = sh = 0
    while True:
        x = b[p]; p += 1; r |= (x & 0x7f) << sh; sh += 7
        if not x & 0x80: return r, p
def _sleb(b, p):
    r = sh = 0
    while True:
        x = b[p]; p += 1; r |= (x & 0x7f) << sh; sh += 7
        if not x & 0x80:
            if x & 0x40: r -= 1 << sh
            return r, p

def parse_dyld_binds():
    o = 28; di = None
    for _ in range(ncmds):
        cmd, cs = struct.unpack('<II', d[o:o+8])
        if cmd in (0x22, 0x80000022): di = struct.unpack('<10I', d[o+8:o+48])
        o += cs
    if not di: return []
    bind_off, bind_sz = di[2], di[3]
    b = d[bind_off:bind_off+bind_sz]; p = 0; out = []; name = None; addr = 0; addend = 0
    while p < len(b):
        op = b[p]; imm = op & 0xf; opc = op & 0xf0; p += 1
        if opc in (0x00, 0x10, 0x30, 0x50): pass
        elif opc == 0x20: _, p = _uleb(b, p)
        elif opc == 0x40:
            e = b.index(b'\0', p); name = b[p:e].decode(); p = e + 1
        elif opc == 0x60: addend, p = _sleb(b, p)
        elif opc == 0x70:
            a, p = _uleb(b, p); addr = segs[imm][1] + a
        elif opc == 0x80:
            a, p = _uleb(b, p); addr = (addr + a) & 0xffffffff
        elif opc == 0x90: out.append((addr, name, addend)); addr += 4
        elif opc == 0xa0: out.append((addr, name, addend)); a, p = _uleb(b, p); addr += 4 + a
        elif opc == 0xb0: out.append((addr, name, addend)); addr += 4 + imm * 4
        elif opc == 0xc0:
            cnt, p = _uleb(b, p); skip, p = _uleb(b, p)
            for _ in range(cnt): out.append((addr, name, addend)); addr += 4 + skip
        else: raise ValueError('bind opcode %x' % op)
    return out
data_binds = parse_dyld_binds()

stubs = indirect('__symbol_stub', secs['__symbol_stub']['r2'])
nlptrs = indirect('__nl_symbol_ptr', 4) + (indirect('__got', 4) if '__got' in secs else [])
STUB_LO = secs['__symbol_stub']['addr']
STUB_HI = STUB_LO + secs['__symbol_stub']['size']
stub_set = {a for a, _ in stubs}

TEXT = secs['__text']
T0, T1 = TEXT['addr'], TEXT['addr'] + TEXT['size']
text = d[TEXT['off']:TEXT['off']+TEXT['size']]
open(OUT + '/.text.bin', 'wb').write(text)

# ---------------------------------------------------------------- function discovery
def u32(a): return struct.unpack('<I', a)[0]
def rd_uleb(b, p):
    r = s = 0
    while True:
        x = b[p]; p += 1; r |= (x & 0x7f) << s; s += 7
        if not x & 0x80: return r, p
def enc_read(b, p, enc, base):
    if enc == 0xff: return None, p
    f = enc & 0x0f
    if f in (0x0, 0x3, 0x4): v = u32(b[p:p+4]); n = 4
    elif f == 0xb: v = struct.unpack('<i', b[p:p+4])[0]; n = 4
    else: raise ValueError('enc %x' % enc)
    if enc & 0x70 == 0x10: v += base + p
    return v & 0xffffffff, p + n

eh = secs['__eh_frame']
ehb = d[eh['off']:eh['off']+eh['size']]
starts = set()
fde_info = {}   # start -> (end, lsda)
cies = {}
p = 0
while p + 4 <= len(ehb):
    ln = u32(ehb[p:p+4])
    if ln == 0: break
    body = p + 4; end = body + ln
    cid = u32(ehb[body:body+4])
    if cid == 0:   # CIE
        q = body + 4; ver = ehb[q]; q += 1
        aug = ehb[q:ehb.index(b'\0', q)]; q += len(aug) + 1
        _, q = rd_uleb(ehb, q); _, q = rd_uleb(ehb, q)   # code/data align
        q = q + 1 if ver == 1 else rd_uleb(ehb, q)[1]     # return reg
        renc = lenc = 0x00
        if aug.startswith(b'z'):
            alen, q = rd_uleb(ehb, q); a0 = q
            for ch in aug[1:]:
                c = chr(ch)
                if c == 'R': renc = ehb[q]; q += 1
                elif c == 'L': lenc = ehb[q]; q += 1
                elif c == 'P':
                    penc = ehb[q]; q += 1; _, q = enc_read(ehb, q, penc, eh['addr'])
        cies[p] = (renc, lenc, aug)
    else:          # FDE
        cp = body - cid
        renc, lenc, aug = cies[cp]
        q = body + 4
        pc, q = enc_read(ehb, q, renc, eh['addr'])
        rng, q = enc_read(ehb, q, renc & 0x0f, eh['addr'])
        lsda = None
        if aug.startswith(b'z'):
            alen, q = rd_uleb(ehb, q)
            if b'L' in aug and lenc != 0xff and alen:
                lsda, _ = enc_read(ehb, q, lenc, eh['addr'])
        if T0 <= pc < T1:
            starts.add(pc); fde_info[pc] = (pc + rng, lsda)
    p = end

for n, a in defined.items():
    if T0 <= a < T1: starts.add(a)


# ---------------------------------------------------------------- C++ exception tables (LSDA)
arrs = {}
all_lpads = []      # (call-site range start, landing pad)
lsda_sites = {}     # fde start -> [(cs_start, cs_len, lpad, array-name)]
def parse_lsda(lsda, fstart):
    b = gread(lsda, 0x4000); p = 0
    lpenc = b[p]; p += 1; lpstart = fstart
    if lpenc != 0xff: lpstart, p = enc_read(b, p, lpenc, lsda)
    ttenc = b[p]; p += 1; ttbase = None
    if ttenc != 0xff:
        off, p = rd_uleb(b, p); ttbase = p + off
    csenc = b[p]; p += 1
    cslen, p = rd_uleb(b, p); cs_end = p + cslen
    def rdv(q, enc):
        f = enc & 0x0f
        if f == 0x01: return rd_uleb(b, q)
        if f == 0x03: return struct.unpack('<I', b[q:q+4])[0], q + 4
        if f == 0x0b: return struct.unpack('<i', b[q:q+4])[0], q + 4
        raise ValueError('callsite enc %x' % enc)
    def tentry(idx):
        pos = ttbase - idx * 4
        v = struct.unpack('<i', b[pos:pos+4])[0]
        if v == 0: return None
        if ttenc & 0x70 == 0x10: v += lsda + pos
        return (v & 0xffffffff, 1 if ttenc & 0x80 else 0)
    def chain(act):
        recs = []; pos = cs_end + act - 1
        while True:
            fl, p2 = _sleb(b, pos); nx, _ = _sleb(b, p2)
            if fl == 0: recs.append((0, 0, ()))
            elif fl > 0:
                t = tentry(fl); recs.append((fl, 2, ()) if t is None else (fl, 1, (t,)))
            else:
                lst = []; q2 = ttbase - fl - 1
                while True:
                    ix, q2 = rd_uleb(b, q2)
                    if ix == 0: break
                    lst.append(tentry(ix))
                recs.append((fl, 3, tuple(t for t in lst if t)))
            if nx == 0: break
            pos = p2 + nx
        return tuple(recs)
    out = []; q = p
    while q < cs_end:
        st, q = rdv(q, csenc); ln, q = rdv(q, csenc); lp, q = rdv(q, csenc); act, q = rd_uleb(b, q)
        name = None
        if lp:
            recs = chain(act) if act else ((0, 0, ()),)
            name = arrs.setdefault(recs, 'LPA_%d' % len(arrs))
        out.append((lpstart + st, ln, (lpstart + lp) if lp else 0, name))
    return out

for _fs, (_fe, _ls) in sorted(fde_info.items()):
    if _ls and T0 <= _fs < T1:
        lsda_sites[_fs] = parse_lsda(_ls, _fs)
        for _a, _l, _lp, _n in lsda_sites[_fs]:
            if _lp: all_lpads.append((_a, _lp))   # landing pads become labels inside their function
print('LSDAs:', len(lsda_sites), ' call sites:', sum(len(v) for v in lsda_sites.values()),
      ' landing pads:', sum(1 for v in lsda_sites.values() for e in v if e[2]), ' action chains:', len(arrs))

def fde_base(a):
    for b, (e, _) in fde_info.items():
        if b <= a < e: return b
    return None
def make_cs(fs):
    base = fde_base(fs)
    sites = lsda_sites.get(base, [])
    def lookup(x):
        for st, ln, lp, nm in sites:
            if st <= x < st + ln: return (lp, nm)
        return None
    return lookup

# ---------------------------------------------------------------- disassemble (GNU objdump)
dis = subprocess.run([os.environ.get('OBJDUMP','objdump'), '-D', '-b', 'binary', '-m', 'i386', '-M', 'intel',
                      '--adjust-vma=0x%x' % T0, OUT + '/.text.bin'],
                     capture_output=True, text=True).stdout
insns = []   # (addr, text)
for line in dis.splitlines():
    f = line.split('\t')
    if len(f) >= 3 and re.match(r'\s+[0-9a-f]+:$', f[0]):
        insns.append((int(f[0].strip()[:-1], 16), f[2].strip()))
addrs = [a for a, _ in insns]
nxt = {addrs[i]: addrs[i+1] for i in range(len(addrs)-1)}
nxt[addrs[-1]] = T1

# direct call targets are function starts too
CALL_RE = re.compile(r'^call\s+0x([0-9a-f]+)$')
for a, t in insns:
    m = CALL_RE.match(t)
    if m:
        tg = int(m.group(1), 16)
        if T0 <= tg < T1: starts.add(tg)
starts.add(T0)
starts = sorted(s for s in starts if T0 <= s < T1)
fend = {}
def compute_fend():
    global starts
    starts = sorted(set(starts))
    fend.clear()
    for i, s in enumerate(starts):
        nxt_start = starts[i+1] if i+1 < len(starts) else T1
        # clamp to the FDE range: anything between FDE end and the next function is inline data
        # (switch tables, constants) or padding and must not be lifted as code
        if s in fde_info: fend[s] = min(nxt_start, fde_info[s][0])
        else:
            enc = [e for b, (e, _) in fde_info.items() if b <= s < e]   # enclosing FDE, if any
            fend[s] = min([nxt_start] + enc)
compute_fend()

def redis(lo, hi):
    out = subprocess.run([os.environ.get('OBJDUMP','objdump'),'-D','-b','binary','-m','i386','-M','intel','--adjust-vma=0x%x' % T0,
                          '--start-address=0x%x' % lo, '--stop-address=0x%x' % hi, OUT + '/.text.bin'],
                         capture_output=True, text=True).stdout
    r = []
    for line in out.splitlines():
        f = line.split('\t')
        if len(f) >= 3 and re.match(r'\s+[0-9a-f]+:$', f[0]): r.append((int(f[0].strip()[:-1], 16), f[2].strip()))
    return r

import bisect
JT_RE = re.compile(r'^(?:jmp|j[a-z]+|call)\s+0x([0-9a-f]+)$')
_round = 0
while True:
    # resync: a function start not on a linear-sweep instruction boundary means the sweep was thrown
    # off by stray bytes before it; re-disassemble that function from its true start.
    _have = {a for a, _ in insns}
    for _s in starts:
        if _s not in _have:
            _new = redis(_s, fend[_s])
            insns = [(a, t) for a, t in insns if not (_s <= a < fend[_s])] + _new
    insns.sort()
    _have = {a for a, _ in insns}
    def owner(a):
        k = bisect.bisect_right(starts, a) - 1
        return starts[k] if k >= 0 and a < fend[starts[k]] else None
    new = set()
    for a, t in insns:
        m = JT_RE.match(t)
        if not m: continue
        tg = int(m.group(1), 16)
        if not (T0 <= tg < T1) or tg in starts: continue
        if owner(tg) != owner(a): new.add(tg)     # control leaves the function: target must be an entry
    # PIC switch tables:  pop R1 ; ... ; add R,[R1+idx*4+disp] ; jmp R  -> every table entry is a possible jump target.
    # A target owned by a different function than the jump must be an entry point (the dispatcher can only land on entries).
    _ia = [a for a, _ in insns]
    for _k, (a, t) in enumerate(insns):
        if not re.match(r'^jmp\s+e[a-d]x$|^jmp\s+e[sd]i$', t): continue
        _tbl = None
        for _j in range(_k - 1, max(_k - 9, -1), -1):
            _m = re.search(r'DWORD PTR \[(e[a-z]{2})\+e[a-z]{2}\*4\+0x([0-9a-f]+)\]', insns[_j][1])
            if _m: _tbl = (_m.group(1), int(_m.group(2), 16), _j); break
        if not _tbl: continue
        _base = None
        for _j in range(_tbl[2], max(_tbl[2] - 40, -1), -1):
            if re.fullmatch(r'pop\s+' + _tbl[0], insns[_j][1]): _base = insns[_j][0]; break
        if _base is None: continue
        _fb = fde_base(a)
        if _fb is None: continue
        _lo, _hi = _fb, fde_info[_fb][0]
        _ta = _base + _tbl[1]
        for _e in range(512):
            _o = _ta + 4 * _e - T0
            if _o < 0 or _o + 4 > len(text): break
            _tg = (_base + int.from_bytes(text[_o:_o + 4], 'little')) & 0xffffffff
            if not (_lo <= _tg < _hi) or _tg not in _have: break
            if _tg not in starts and owner(_tg) != owner(a): new.add(_tg)
    for _cs, _lp in all_lpads:
        if _lp not in starts and (_lp in _have) and owner(_lp) != owner(_cs): new.add(_lp)
    _round += 1
    if not new: break
    starts += list(new); compute_fend()
print('function-start fixpoint rounds:', _round, ' functions:', len(starts))
addrs = [a for a, _ in insns]
nxt = {addrs[i]: addrs[i+1] for i in range(len(addrs)-1)}
nxt[addrs[-1]] = T1

# ---------------------------------------------------------------- operand model
R32 = ['eax','ecx','edx','ebx','esp','ebp','esi','edi']
R16 = ['ax','cx','dx','bx','sp','bp','si','di']
R8L = ['al','cl','dl','bl']; R8H = ['ah','ch','dh','bh']
SZ = {'BYTE':8,'WORD':16,'DWORD':32,'QWORD':64,'XMMWORD':128,'TBYTE':80}
CT = {8:'uint8_t',16:'uint16_t',32:'uint32_t',64:'uint64_t'}
ST = {8:'int8_t',16:'int16_t',32:'int32_t',64:'int64_t'}

class Op:
    def __init__(s, kind, size=None, **kw): s.kind, s.size = kind, size; s.__dict__.update(kw)

def split_ops(s):
    out, depth, cur = [], 0, ''
    for ch in s:
        if ch == '[': depth += 1
        if ch == ']': depth -= 1
        if ch == ',' and depth == 0: out.append(cur); cur = ''
        else: cur += ch
    if cur: out.append(cur)
    return [x.strip() for x in out]

def addr_expr(inner):
    terms = re.findall(r'([+-]?)([^+-]+)', inner.replace(' ', ''))
    parts = []
    disp = 0
    for sign, t in terms:
        if '*' in t:
            r, sc = t.split('*'); parts.append('c->r[%d]*%s' % (R32.index(r), sc))
        elif t in R32: parts.append('c->r[%d]' % R32.index(t))
        else:
            v = int(t, 16); disp += -v if sign == '-' else v
    parts.append('%du' % (disp & 0xffffffff))
    return '(uint32_t)(%s)' % '+'.join(parts)

def parse_op(s, hint=None):
    s = s.strip()
    m = re.match(r'^(?:(BYTE|WORD|DWORD|QWORD|XMMWORD|TBYTE) PTR )?(?:[cdefgs]s:)?(?:\[(.*)\]|(0x[0-9a-f]+))$', s)
    if m and (m.group(2) is not None or m.group(3) is not None) and not re.match(r'^0x[0-9a-f]+$', s):
        sz = SZ[m.group(1)] if m.group(1) else hint
        a = addr_expr(m.group(2)) if m.group(2) is not None else '%su' % m.group(3)
        return Op('mem', sz, addr=a)
    if s in R32: return Op('reg', 32, idx=R32.index(s))
    if s in R16: return Op('reg', 16, idx=R16.index(s))
    if s in R8L: return Op('reg', 8, idx=R8L.index(s), hi=False)
    if s in R8H: return Op('reg', 8, idx=R8H.index(s), hi=True)
    if re.match(r'^xmm[0-7]$', s): return Op('xmm', 128, idx=int(s[3]))
    m = re.match(r'^st(?:\((\d)\))?$', s)
    if m: return Op('st', 80, idx=int(m.group(1) or 0))
    if re.match(r'^-?0x[0-9a-f]+$', s) or re.match(r'^-?\d+$', s):
        return Op('imm', hint, val=int(s, 0))
    raise ValueError('operand: ' + s)

def rd(op, size=None):
    sz = size or op.size
    if op.kind == 'reg':
        if sz == 32: return 'c->r[%d]' % op.idx
        if sz == 16: return '(uint16_t)c->r[%d]' % op.idx
        return '(uint8_t)(c->r[%d]>>%d)' % (op.idx, 8 if op.hi else 0)
    if op.kind == 'mem': return 'ld%d(%s)' % (sz, op.addr)
    if op.kind == 'imm': return '%du' % (op.val & ((1 << sz) - 1)) if sz < 64 else '%dull' % op.val
    raise ValueError('rd ' + op.kind)

def wr(op, v, size=None):
    sz = size or op.size
    if op.kind == 'reg':
        if sz == 32: return 'c->r[%d]=%s;' % (op.idx, v)
        if sz == 16: return 'c->r[%d]=(c->r[%d]&0xffff0000u)|(uint16_t)(%s);' % (op.idx, op.idx, v)
        sh = 8 if op.hi else 0
        return 'c->r[%d]=(c->r[%d]&~(0xffu<<%d))|((uint32_t)(uint8_t)(%s)<<%d);' % (op.idx, op.idx, sh, v, sh)
    if op.kind == 'mem': return 'st%d(%s,%s);' % (sz, op.addr, v)
    raise ValueError('wr ' + op.kind)

CC = {
 'e':'ZF','z':'ZF','ne':'!ZF','nz':'!ZF','l':'(SF!=OF)','nge':'(SF!=OF)','ge':'(SF==OF)','nl':'(SF==OF)',
 'le':'(ZF||SF!=OF)','ng':'(ZF||SF!=OF)','g':'(!ZF&&SF==OF)','nle':'(!ZF&&SF==OF)',
 'b':'CF','c':'CF','nae':'CF','ae':'!CF','nb':'!CF','nc':'!CF','be':'(CF||ZF)','na':'(CF||ZF)',
 'a':'(!CF&&!ZF)','nbe':'(!CF&&!ZF)','s':'SF','ns':'!SF','o':'OF','no':'!OF','p':'PF','pe':'PF','np':'!PF','po':'!PF'}

def alu(m, dst, src, N):
    T, S = CT[N], ST[N]
    msb = N - 1
    a, b = rd(dst), rd(src, N) if src.kind != 'imm' else rd(Op('imm', N, val=src.val), N)
    pre = '{%s a=%s,b=%s;%s r;' % (T, a, b, T)
    zs = 'ZF=(r==0);SF=(r>>%d)&1;' % msb
    if m == 'add':  body = 'r=a+b;CF=r<a;OF=((a^r)&(b^r))>>%d&1;' % msb
    elif m in ('sub','cmp'): body = 'r=a-b;CF=a<b;OF=((a^b)&(a^r))>>%d&1;' % msb
    elif m == 'adc': body = '{uint32_t ci=CF;r=a+b+ci;CF=ci?(r<=a):(r<a);OF=((a^r)&(b^r))>>%d&1;}' % msb
    elif m == 'sbb': body = '{uint32_t ci=CF;r=a-b-ci;CF=ci?(a<=b):(a<b);OF=((a^b)&(a^r))>>%d&1;}' % msb
    elif m in ('and','test'): body = 'r=a&b;CF=0;OF=0;'
    elif m == 'or':  body = 'r=a|b;CF=0;OF=0;'
    elif m == 'xor': body = 'r=a^b;CF=0;OF=0;'
    post = '' if m in ('cmp','test') else wr(dst, 'r')
    return pre + body + zs + post + 'PF=PARITY(r);}'

def lift_insn(addr, txt, fs, fe, labels, ctx):
    ctx.setdefault('cs', lambda x: None)
    """return list of C statements for one instruction; may add to ctx['indirect'] flag"""
    nx = nxt[addr]
    pre = ''
    t = txt
    lock = False
    while True:
        m = re.match(r'^(rep|repz|repnz|repe|repne|lock|bnd|notrack|data16|cs|ds|es|ss|fs|gs)\s+(.*)$', t)
        if not m: break
        if m.group(1) == 'lock': lock = True
        elif m.group(1) in ('rep','repz','repe'): pre = 'rep'
        elif m.group(1) in ('repnz','repne'): pre = 'repnz'
        t = m.group(2)
    if t in ('cs','ds','es','ss','data16') or t.startswith('nop') or t.startswith('xchg   ax,ax') or t == 'fwait' or t in ('cld',) and False:
        return []
    parts = t.split(None, 1)
    mn = parts[0]
    ops_s = split_ops(parts[1]) if len(parts) > 1 else []
    def PO(i, hint=None): return parse_op(ops_s[i], hint)
    L = []
    def emit(s): L.append(s)
    def target(a):
        return a
    def jmp_to(tg, cond=None):
        c = 'if(%s) ' % cond if cond else ''
        if fs <= tg < fe:
            labels.add(tg); return '%sgoto L%x;' % (c, tg)
        if tg in stub_set or STUB_LO <= tg < STUB_HI:
            return '%s{call_stub(c,0x%xu);return;}' % (c, tg)
        return '%s{F_%x(c);return;}' % (c, tg)
    try:
        if mn == 'mov':
            a = PO(0); b = PO(1, a.size if a.kind != 'imm' else None)
            if a.kind == 'reg' or a.kind == 'mem':
                sz = a.size or b.size
                if b.kind == 'imm': b.size = sz
                emit(wr(a, rd(b, sz), sz))
        elif mn in ('movzx', 'movsx'):
            a = PO(0); b = PO(1)
            cast = ST[b.size] if mn == 'movsx' else CT[b.size]
            emit(wr(a, '(%s)(%s)(%s)' % (CT[a.size], cast, rd(b))))
        elif mn == 'lea':
            a = PO(0); b = PO(1); emit(wr(a, b.addr))
        elif mn == 'push':
            a = PO(0, 32)
            v = '%du' % (a.val & 0xffffffff) if a.kind == 'imm' else rd(a, 32)
            emit('{uint32_t v=%s;c->r[4]-=4;st32(c->r[4],v);}' % v)
        elif mn == 'pop':
            a = PO(0, 32); emit('{uint32_t v=ld32(c->r[4]);c->r[4]+=4;%s}' % wr(a, 'v', 32))
        elif mn == 'call':
            def W(callstmt):
                info = ctx['cs'](nx - 1)
                if info and info[0]:
                    lp = info[0]
                    if fs <= lp < fe: labels.add(lp); land = 'goto L%x;' % lp          # same piece: plain label
                    else: land = 'F_%x(c);' % lp                                        # other piece: tail into it
                    return ('{uint32_t _sp=c->r[4],_b=c->r[3],_s=c->r[6],_d=c->r[7],_p=c->r[5];%s'
                            'if(UNW(c)){if(unwind_land(c,%s)){c->r[4]=_sp;c->r[3]=_b;c->r[6]=_s;c->r[7]=_d;c->r[5]=_p;%s}return;}}'
                            % (callstmt, info[1], land))
                return '{%s if(UNW(c))return;}' % callstmt
            if re.match(r'^0x[0-9a-f]+$', ops_s[0]):
                tg = int(ops_s[0], 16)
                if tg == nx:
                    emit('c->r[4]-=4;st32(c->r[4],0x%xu);' % nx)
                elif tg in stub_set or STUB_LO <= tg < STUB_HI:
                    emit(W('c->r[4]-=4;st32(c->r[4],0x%xu);call_stub(c,0x%xu);' % (nx, tg)))
                else:
                    emit(W('c->r[4]-=4;st32(c->r[4],0x%xu);F_%x(c);' % (nx, tg)))
            else:
                a = PO(0, 32)
                emit(W('{uint32_t t=%s;c->r[4]-=4;st32(c->r[4],0x%xu);guest_call(c,t);}' % (rd(a, 32), nx)))
        elif mn == 'ret':
            n = int(ops_s[0], 16) if ops_s else 0
            emit('c->r[4]+=%d;return;' % (4 + n))
        elif mn == 'jmp':
            if re.match(r'^0x[0-9a-f]+$', ops_s[0]):
                emit(jmp_to(int(ops_s[0], 16)))
            else:
                a = PO(0, 32); ctx['indirect'] = True
                emit('{uint32_t t=%s;goto *DISPATCH_LABEL;}' % rd(a, 32) if False else
                     '{uint32_t t=%s;JMP_SWITCH_%x}' % (rd(a, 32), fs))
        elif mn.startswith('j') and mn[1:] in CC:
            emit(jmp_to(int(ops_s[0], 16), CC[mn[1:]]))
        elif mn in ('add','sub','adc','sbb','and','or','xor','cmp','test'):
            a = PO(0); b = PO(1, a.size)
            if b.kind == 'imm': b.size = a.size
            if lock: emit('GLOCK();')
            emit(alu(mn, a, b, a.size))
            if lock: emit('GUNLOCK();')
        elif mn in ('inc', 'dec'):
            a = PO(0); N = a.size; T = CT[N]
            if lock: emit('GLOCK();')
            emit('{%s a=%s,r=a%s1;OF=%s;ZF=(r==0);SF=(r>>%d)&1;PF=PARITY(r);%s}' % (
                T, rd(a), '+' if mn == 'inc' else '-',
                '(r==(%s)(1u<<%d))' % (T, N-1) if mn == 'inc' else '(a==(%s)(1u<<%d))' % (T, N-1), N-1, wr(a, 'r')))
            if lock: emit('GUNLOCK();')
        elif mn == 'neg':
            a = PO(0); N = a.size; T = CT[N]
            emit('{%s a=%s,r=(%s)(0-a);CF=(a!=0);OF=(a==(%s)(1u<<%d));ZF=(r==0);SF=(r>>%d)&1;PF=PARITY(r);%s}' % (T, rd(a), T, T, N-1, N-1, wr(a, 'r')))
        elif mn == 'not':
            a = PO(0); emit(wr(a, '(%s)~%s' % (CT[a.size], rd(a))))
        elif mn in ('shl','sal','shr','sar','rol','ror'):
            a = PO(0); N = a.size; T = CT[N]; S = ST[N]
            cnt = '1' if len(ops_s) == 1 else ('%d' % (int(ops_s[1], 0) & 31) if re.match(r'^(0x)?[0-9a-f]+$', ops_s[1]) and ops_s[1] not in R8L+R8H else 'n_')
            cexpr = 'c->r[1]&31' if ops_s[-1] == 'cl' else cnt
            if mn in ('shl','sal'):
                body = 'r=(%s)(a<<n);CF=(a>>(%d-n))&1;OF=((r>>%d)&1)^CF;' % (T, N, N-1)
            elif mn == 'shr':
                body = 'r=(%s)(a>>n);CF=(a>>(n-1))&1;OF=(a>>%d)&1;' % (T, N-1)
            elif mn == 'sar':
                body = 'r=(%s)((%s)a>>n);CF=((%s)a>>(n-1))&1;OF=0;' % (T, S, S)
            elif mn == 'rol':
                body = 'r=(%s)((a<<(n%%%d))|(a>>((%d-n%%%d)%%%d)));CF=r&1;OF=((r>>%d)&1)^CF;' % (T, N, N, N, N, N-1)
            else:
                body = 'r=(%s)((a>>(n%%%d))|(a<<((%d-n%%%d)%%%d)));CF=(r>>%d)&1;OF=((r>>%d)&1)^((r>>%d)&1);' % (T, N, N, N, N, N-1, N-1, N-2)
            flags = '' if mn in ('rol','ror') else 'ZF=(r==0);SF=(r>>%d)&1;PF=PARITY(r);' % (N-1)
            emit('{uint32_t n=%s;if(n){%s a=%s,r;%s%s%s}}' % (cexpr, T, rd(a), body, flags, wr(a, 'r')))
        elif mn == 'imul':
            if len(ops_s) == 1:
                a = PO(0); N = a.size
                if N == 32: emit('{int64_t p=(int64_t)(int32_t)c->r[0]*(int32_t)%s;c->r[0]=(uint32_t)p;c->r[2]=(uint32_t)(p>>32);CF=OF=(p!=(int32_t)p);}' % rd(a))
                else: raise ValueError('imul1 %d' % N)
            else:
                a = PO(0); b = PO(1, a.size)
                if len(ops_s) == 3:
                    c3 = PO(2, a.size); x, y = rd(b), '%d' % (c3.val if c3.val < 0x80000000 else c3.val - (1 << 32))
                else:
                    x, y = rd(a), (rd(b) if b.kind != 'imm' else '%d' % (b.val if b.val < 0x80000000 else b.val - (1 << 32)))
                if a.size == 32:
                    emit('{int64_t p=(int64_t)(int32_t)(%s)*(int32_t)(%s);CF=OF=(p!=(int32_t)p);%s}' % (x, y, wr(a, '(uint32_t)p')))
                else:
                    emit('{int32_t p=(int32_t)(int16_t)(%s)*(int32_t)(int16_t)(%s);CF=OF=(p!=(int16_t)p);%s}' % (x, y, wr(a, '(uint16_t)p')))
        elif mn == 'mul':
            a = PO(0); assert a.size == 32
            emit('{uint64_t p=(uint64_t)c->r[0]*%s;c->r[0]=(uint32_t)p;c->r[2]=(uint32_t)(p>>32);CF=OF=(c->r[2]!=0);}' % rd(a))
        elif mn == 'div':
            a = PO(0); assert a.size == 32
            emit('{uint64_t n=((uint64_t)c->r[2]<<32)|c->r[0];uint32_t v=%s;if(!v)guest_fault(c,0x%x,"div0");c->r[0]=(uint32_t)(n/v);c->r[2]=(uint32_t)(n%%v);}' % (rd(a), addr))
        elif mn == 'idiv':
            a = PO(0); assert a.size == 32
            emit('{int64_t n=(int64_t)(((uint64_t)c->r[2]<<32)|c->r[0]);int32_t v=(int32_t)%s;if(!v)guest_fault(c,0x%x,"idiv0");c->r[0]=(uint32_t)(int32_t)(n/v);c->r[2]=(uint32_t)(int32_t)(n%%v);}' % (rd(a), addr))
        elif mn == 'cdq': emit('c->r[2]=(uint32_t)((int32_t)c->r[0]>>31);')
        elif mn == 'cwde': emit('c->r[0]=(uint32_t)(int32_t)(int16_t)c->r[0];')
        elif mn.startswith('set') and mn[3:] in CC:
            a = PO(0, 8); emit(wr(a, '(%s)?1:0' % CC[mn[3:]], 8))
        elif mn.startswith('cmov') and mn[4:] in CC:
            a = PO(0); b = PO(1, a.size); emit('if(%s){%s}' % (CC[mn[4:]], wr(a, rd(b))))
        elif mn == 'xchg':
            a = PO(0); b = PO(1, a.size)
            if lock or a.kind == 'mem' or b.kind == 'mem': emit('GLOCK();')
            emit('{%s x=%s,y=%s;%s%s}' % (CT[a.size], rd(a), rd(b), wr(a, 'y'), wr(b, 'x')))
            if lock or a.kind == 'mem' or b.kind == 'mem': emit('GUNLOCK();')
        elif mn == 'xadd':
            a = PO(0); b = PO(1, a.size)
            emit('GLOCK();{uint32_t x=%s,y=%s,r=x+y;CF=r<x;ZF=(r==0);SF=r>>31;OF=((x^r)&(y^r))>>31;%s%s}GUNLOCK();' % (rd(a), rd(b), wr(b, 'x'), wr(a, 'r')))
        elif mn == 'cmpxchg':
            a = PO(0); b = PO(1, a.size)
            emit('GLOCK();{uint32_t x=%s,e=c->r[0];ZF=(x==e);if(ZF){%s}else{c->r[0]=x;}}GUNLOCK();' % (rd(a), wr(a, rd(b))))
        elif mn == 'shld':
            a = PO(0); b = PO(1, 32); n = int(ops_s[2], 0) & 31
            emit('{uint32_t d=%s,s=%s;if(%d){CF=(d>>(32-%d))&1;uint32_t r=(d<<%d)|(s>>(32-%d));ZF=(r==0);SF=r>>31;PF=PARITY(r);%s}}' % (rd(a), rd(b), n, n, n, n, wr(a, 'r')))
        elif mn == 'bswap':
            a = PO(0); emit(wr(a, '__builtin_bswap32(%s)' % rd(a)))
        elif mn == 'bt':
            a = PO(0); b = PO(1, 32); emit('CF=(%s>>(%s&31))&1;' % (rd(a), rd(b, 32) if b.kind != 'imm' else '%d' % b.val))
        elif mn in ('cld',): emit('c->df=0;')
        elif mn in ('std',): emit('c->df=1;')
        elif mn in ('movs', 'stos'):
            sz = 8 if 'BYTE' in t else 16 if 'WORD' in t and 'DWORD' not in t else 32
            if mn == 'stos':
                body = 'st%d(c->r[7],c->r[0]);c->r[7]+=c->df?-%d:%d;' % (sz, sz//8, sz//8)
            else:
                body = 'st%d(c->r[7],ld%d(c->r[6]));c->r[7]+=c->df?-%d:%d;c->r[6]+=c->df?-%d:%d;' % (sz, sz, sz//8, sz//8, sz//8, sz//8)
            emit('while(c->r[1]){%sc->r[1]--;}' % body if pre else '{%s}' % body)
        elif mn == 'leave': emit('c->r[4]=c->r[5];c->r[5]=ld32(c->r[4]);c->r[4]+=4;')
        # ---------------- SSE (scalar float/double + 128-bit moves)
        elif mn in ('movss', 'movsd') and ops_s and ('xmm' in ops_s[0] or 'xmm' in ops_s[1]):
            dbl = mn == 'movsd'; f = 'd' if dbl else 'f'; sz = 64 if dbl else 32
            a = PO(0, sz); b = PO(1, sz)
            if a.kind == 'xmm' and b.kind == 'mem':
                emit('{c->x[%d].q[1]=0;c->x[%d].u[1]=0;c->x[%d].u[2]=0;c->x[%d].u[3]=0;}' % ((a.idx,)*4) if not dbl else '{c->x[%d].q[1]=0;}' % a.idx)
                emit('c->x[%d].%s[0]=ld%s(%s);' % (a.idx, f, f, b.addr))
                if not dbl: emit('c->x[%d].u[1]=0;c->x[%d].u[2]=0;c->x[%d].u[3]=0;' % ((a.idx,)*3))
            elif a.kind == 'xmm': emit('c->x[%d].%s[0]=c->x[%d].%s[0];' % (a.idx, f, b.idx, f))
            else: emit('st%s(%s,c->x[%d].%s[0]);' % (f, a.addr, b.idx, f))
        elif mn in ('movaps','movapd','movups','movupd','movdqa','movdqu'):
            a = PO(0, 128); b = PO(1, 128)
            src = 'c->x[%d]' % b.idx if b.kind == 'xmm' else 'ldx(%s)' % b.addr
            emit('c->x[%d]=%s;' % (a.idx, src) if a.kind == 'xmm' else 'stx(%s,c->x[%d]);' % (a.addr, b.idx))
        elif mn == 'movd':
            a = PO(0, 32); b = PO(1, 32)
            if a.kind == 'xmm': emit('{c->x[%d].q[1]=0;c->x[%d].u[0]=%s;c->x[%d].u[1]=0;}' % (a.idx, a.idx, rd(b, 32), a.idx))
            else: emit(wr(a, 'c->x[%d].u[0]' % b.idx, 32))
        elif mn in ('xorps','xorpd','andps','andpd','orps','orpd','andnps','pxor','pand','por'):
            a = PO(0, 128); b = PO(1, 128)
            src = 'c->x[%d]' % b.idx if b.kind == 'xmm' else 'ldx(%s)' % b.addr
            op = {'xor':'^','and':'&','or':'|'}[re.sub(r'(ps|pd)$', '', mn.replace('pxor','xor').replace('pand','and').replace('por','or'))[:3] if not mn.startswith('andn') else 'and']
            if mn.startswith('andn'):
                emit('{XMM s=%s;c->x[%d].q[0]=~c->x[%d].q[0]&s.q[0];c->x[%d].q[1]=~c->x[%d].q[1]&s.q[1];}' % (src, a.idx, a.idx, a.idx, a.idx))
            else:
                emit('{XMM s=%s;c->x[%d].q[0]%s=s.q[0];c->x[%d].q[1]%s=s.q[1];}' % (src, a.idx, op, a.idx, op))
        elif re.match(r'^(add|sub|mul|div|min|max|sqrt)s[sd]$', mn):
            dbl = mn.endswith('sd'); f = 'd' if dbl else 'f'; sz = 64 if dbl else 32
            a = PO(0, sz); b = PO(1, sz)
            src = 'c->x[%d].%s[0]' % (b.idx, f) if b.kind == 'xmm' else 'ld%s(%s)' % (f, b.addr)
            k = mn[:-2]; D = 'c->x[%d].%s[0]' % (a.idx, f)
            e = {'add':'%s+s','sub':'%s-s','mul':'%s*s','div':'%s/s','min':'(%s<s?%s:s)','max':'(%s>s?%s:s)','sqrt':'SQRT_%s(s)'}[k]
            e = e % ((D,) * e.count('%s')) if k != 'sqrt' else e % f
            emit('{%s s=%s;%s=%s;}' % ('double' if dbl else 'float', src, D, e))
        elif mn in ('ucomiss','ucomisd','comiss','comisd'):
            dbl = mn.endswith('sd'); f = 'd' if dbl else 'f'; sz = 64 if dbl else 32
            a = PO(0, sz); b = PO(1, sz)
            src = 'c->x[%d].%s[0]' % (b.idx, f) if b.kind == 'xmm' else 'ld%s(%s)' % (f, b.addr)
            emit('{%s x=c->x[%d].%s[0],y=%s;if(x!=x||y!=y){ZF=PF=CF=1;}else{ZF=(x==y);PF=0;CF=(x<y);}OF=SF=0;}' % ('double' if dbl else 'float', a.idx, f, src))
        elif mn in ('cvtsi2ss', 'cvtsi2sd'):
            a = PO(0); b = PO(1, 32); f = 'd' if mn.endswith('sd') else 'f'
            emit('c->x[%d].%s[0]=(%s)(int32_t)%s;' % (a.idx, f, 'double' if f == 'd' else 'float', rd(b, 32)))
        elif mn in ('cvttss2si', 'cvttsd2si', 'cvtss2si', 'cvtsd2si'):
            a = PO(0); dbl = 'sd' in mn; f = 'd' if dbl else 'f'; b = PO(1, 64 if dbl else 32)
            src = 'c->x[%d].%s[0]' % (b.idx, f) if b.kind == 'xmm' else 'ld%s(%s)' % (f, b.addr)
            emit(wr(a, 'CVTT(%s)' % src if 'cvtt' in mn else 'CVTR(%s)' % src, 32))
        elif mn == 'cvtss2sd':
            a = PO(0); b = PO(1, 32); src = 'c->x[%d].f[0]' % b.idx if b.kind == 'xmm' else 'ldf(%s)' % b.addr
            emit('c->x[%d].d[0]=(double)(%s);' % (a.idx, src))
        elif mn == 'cvtsd2ss':
            a = PO(0); b = PO(1, 64); src = 'c->x[%d].d[0]' % b.idx if b.kind == 'xmm' else 'ldd(%s)' % b.addr
            emit('c->x[%d].f[0]=(float)(%s);' % (a.idx, src))
        elif mn in ('cmpeqss', 'cmpltss', 'cmpless', 'cmpneqss'):
            a = PO(0); b = PO(1, 32); src = 'c->x[%d].f[0]' % b.idx if b.kind == 'xmm' else 'ldf(%s)' % b.addr
            cmpop = {'cmpeqss': '==', 'cmpltss': '<', 'cmpless': '<=', 'cmpneqss': '!='}[mn]
            emit('c->x[%d].u[0]=(c->x[%d].f[0]%s(%s))?0xffffffffu:0;' % (a.idx, a.idx, cmpop, src))
        # ---------------- x87 (used mainly for float/double return values)
        elif mn == 'fld':
            a = PO(0, 32)
            if a.kind == 'st': emit('FPUSH(FST(%d));' % a.idx)
            else: emit('FPUSH(%s);' % ('(double)ldf(%s)' % a.addr if 'DWORD' in t else 'ldd(%s)' % a.addr))
        elif mn == 'fldz': emit('FPUSH(0.0);')
        elif mn == 'fld1': emit('FPUSH(1.0);')
        elif mn in ('fstp', 'fst'):
            a = PO(0, 32)
            pop = 'FPOP();' if mn == 'fstp' else ''
            if a.kind == 'st': emit('FST(%d)=FST(0);%s' % (a.idx, pop))
            elif 'DWORD' in t: emit('stf(%s,(float)FST(0));%s' % (a.addr, pop))
            elif 'QWORD' in t: emit('std_(%s,FST(0));%s' % (a.addr, pop))
            else: raise ValueError('fstp size')
        elif mn == 'fisttp':
            a = PO(0, 32)
            sz = 16 if 'WORD' in t and 'DWORD' not in t else 64 if 'QWORD' in t else 32
            emit('st%d(%s,(%s)FST(0));FPOP();' % (sz, a.addr, CT[sz]))
        elif mn == 'fiadd':
            a = PO(0, 32); emit('FST(0)+=(double)(int32_t)ld32(%s);' % a.addr)
        else:
            raise ValueError('unsupported')
    except Exception as e:
        ctx['unimpl'][mn] += 1
        return ['UNIMPL(c,0x%x,"%s");' % (addr, txt.replace('"', "'").replace('\\', '/'))]
    return L

# ---------------------------------------------------------------- emit
by_func = collections.defaultdict(list)
si = 0
for a, t in insns:
    while si + 1 < len(starts) and starts[si+1] <= a: si += 1
    if starts[si] <= a < fend[starts[si]]: by_func[starts[si]].append((a, t))

stats = dict(funcs=0, insns=0, unimpl=0, indirect_funcs=0)
unimpl = collections.Counter()
FILES = 24
buckets = [[] for _ in range(FILES)]
sizes = [0] * FILES
for fs in starts:
    code = by_func.get(fs, [])
    if not code: continue
    fe = fend[fs]
    labels = set(); body = []
    ctx = dict(indirect=False, unimpl=unimpl, cs=make_cs(fs))
    for a, t in code:
        stm = lift_insn(a, t, fs, fe, labels, ctx)
        body.append((a, stm))
        stats['insns'] += 1
    all_labels = labels
    if ctx['indirect']:
        stats['indirect_funcs'] += 1
        all_labels = {a for a, _ in code}
    out = ['void F_%x(CPU*c){' % fs, ' uint32_t CF=0,ZF=0,SF=0,OF=0,PF=0;(void)CF;(void)ZF;(void)SF;(void)OF;(void)PF;']
    if fs in (0x162ec, 0x1cf7c, 0x1cf94, 0x45daf, 0x4f98a, 0x55f9e): out.append(' guest_dbg(c,0x%x);' % fs)      # diagnostic hooks (cheap, rate-limited in rt.c)
    for a, stm in body:
        if a in all_labels: out.append('L%x:;' % a)
        for s in stm: out.append(' ' + s)
    last = code[-1][1]
    if not re.match(r'^(ret|jmp)\b', last.split(None, 1)[0] + ' ' if False else last):
        out.append(' F_%x(c);return;' % fe if fe in set(starts) else ' guest_fault(c,0x%x,"fell off end");' % fe)
    out.append('}')
    txtf = '\n'.join(out)
    if ctx['indirect']:
        sw = 'switch(t){' + ''.join('case 0x%xu:goto L%x;' % (a, a) for a, _ in code) + 'default:guest_call_noret(c,t);return;}'
        txtf = txtf.replace('JMP_SWITCH_%x' % fs, sw)
    k = min(range(FILES), key=lambda i: sizes[i])
    buckets[k].append(txtf); sizes[k] += len(txtf)
    stats['funcs'] += 1
stats['unimpl'] = sum(unimpl.values())

hdr = '#include "guest.h"\n#include "lsda.h"\n#include "funcs.h"\n'
for i, b in enumerate(buckets):
    open('%s/funcs_%02d.c' % (OUT, i), 'w').write(hdr + '\n'.join(b) + '\n')

fl = [s for s in starts if s in by_func]
with open(OUT + '/funcs.h', 'w') as f:
    f.write('#pragma once\n#include "guest.h"\n')
    for s in fl: f.write('void F_%x(CPU*);\n' % s)
with open(OUT + '/dispatch.c', 'w') as f:
    f.write('#include "funcs.h"\nconst GuestFn guest_fn_table[]={\n')
    for s in fl: f.write('{0x%xu,F_%x},\n' % (s, s))
    f.write('{0,0}};\nconst unsigned guest_fn_count=%d;\n' % len(fl))

def cid(n): return re.sub(r'[^A-Za-z0-9_]', '_', n)
def text_def(n):
    a = defined.get(n or '', 0)
    return a if T0 <= a < T1 else 0
with open(OUT + '/imports.c', 'w') as f:
    f.write('#include "guest.h"\n#include "shims_present.h"   /* generated by build.sh: which shim_* functions actually exist */\n')
    allnames = []
    for a, n in stubs:
        if n and n not in allnames: allnames.append(n)
    binds = {}
    for a, n in nlptrs:
        if n: binds[a] = (n, 0)
    for a, n, ad in data_binds:
        if n: binds[a] = (n, ad)
    for a, (n, ad) in sorted(binds.items()):
        if n not in allnames: allnames.append(n)
    for n in allnames:
        sy = 'shim' + cid(n)
        f.write('#ifdef HAVE_%s\nextern void %s(CPU*);\n#define REF_%s %s\n#else\n#define REF_%s ((GuestFnPtr)0)\n#endif\n' % (sy, sy, sy, sy, sy))
    f.write('const ImportName guest_imports[]={\n')
    for n in allnames: f.write('{"%s",REF_shim%s},\n' % (n, cid(n)))
    f.write('{0,0}};\nconst unsigned guest_import_count=%d;\n' % len(allnames))
    f.write('const ImportStub guest_stubs[]={\n')
    for a, n in stubs: f.write('{0x%xu,"%s",%s,0x%xu},\n' % (a, n, 'REF_shim' + cid(n) if n else '0', text_def(n)))
    f.write('{0,0,0,0}};\nconst unsigned guest_stub_count=%d;\n' % len(stubs))
    f.write('const GuestBind guest_binds[]={\n')
    for a, (n, ad) in sorted(binds.items()):
        f.write('{0x%xu,"%s",0x%xu,%d},\n' % (a, n, defined.get(n, 0), ad))
    f.write('{0,0,0,0}};\nconst unsigned guest_bind_count=%d;\n' % len(binds))
    ini = []
    if '__mod_init_func' in secs:
        s_ = secs['__mod_init_func']
        ini = [struct.unpack('<I', d[s_['off']+4*k:s_['off']+4*k+4])[0] for k in range(s_['size'] // 4)]
    f.write('const uint32_t guest_init_funcs[]={%s0};\nconst unsigned guest_init_count=%d;\n' % (''.join('0x%xu,' % x for x in ini), len(ini)))
with open(OUT + '/lsda.c', 'w') as f:
    f.write('#include "guest.h"\n')
    for recs, name in arrs.items():
        vals = []
        for fl, kind, ts in recs:
            vals += [fl, kind, len(ts)]
            for ad, ind in ts: vals += [ad, ind]
        f.write('const int32_t %s[]={%s,0x7fffffff};\n' % (name, ','.join(str(v if v < 2**31 else v - 2**32) for v in vals)))
with open(OUT + '/lsda.h', 'w') as f:
    f.write('#pragma once\n#include <stdint.h>\n')
    for name in arrs.values(): f.write('extern const int32_t %s[];\n' % name)

# LSDA / FDE metadata for the C++ exception layer (phase 2)
json.dump({'fdes': {hex(k): [hex(v[0]), hex(v[1]) if v[1] else None] for k, v in fde_info.items()}},
          open(OUT + '/fde.json', 'w'))
json.dump({'segments': segs, 'text': [T0, T1]}, open(OUT + '/layout.json', 'w'))
print(json.dumps(stats))
print('unsupported mnemonics:', dict(unimpl.most_common()))
