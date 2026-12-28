"""Translate decoded x86 code to C.

usage: recomp.py <cfg.pkl> <out dir> [--table NAME] [--include PATH] [--hooks FILE]
Writes <out dir>/part_NNN.c, funcs.h (prototypes) and table.c (NAME_table, sorted by address).
--table    prefix of the table (default pk); any other name also prefixes the functions, so two images can share a program
--include  what funcs.h includes (default cpu.h)
--sse      the program needs SSE: tell it that the CPU has it
--hooks    JSON list of {"site":"0x..","target":"0x..","name":"..."}: that call goes to void name(C*) instead
A function that uses anything unsupported raises No(reason); it becomes a stub that traps with
WHY_UNTRANSLATED, so every function in the map always has a symbol f_<address> to call.
"""
import argparse,collections,json,os,pickle,re,sys
# set by main() from the pickle and the options
D={'tables':{},'bad':{}}; I,nxt,FN={},{},{}; CUR=None
IMPORT_LO=IMPORT_HI=0; RUNTIME_CALLS={}; OURS={}; PREFIX=''
R={'eax':0,'ecx':1,'edx':2,'ebx':3,'esp':4,'ebp':5,'esi':6,'edi':7}
R16={k[1:]:v for k,v in R.items()}; R8={'al':(0,0),'cl':(1,0),'dl':(2,0),'bl':(3,0),'ah':(0,8),'ch':(1,8),'dh':(2,8),'bh':(3,8)}
BITS={'b':8,'w':16,'l':32}
class No(Exception): pass
def split(o):
    r=[];d=0;c=''
    for ch in o:
        if ch==',' and d==0: r.append(c.strip());c=''
        else: d+=(ch=='(')-(ch==')');c+=ch
    if c.strip(): r.append(c.strip())
    return r
def ea(o):
    if o.startswith('%fs:'): return 'pk_fs(c,%s)'%ea(o[4:])
    m=re.match(r'^(-?0x[0-9a-f]+)?(?:\(([^)]*)\))?$',o)
    if not m: raise No('ea '+o)
    e=[]
    if m[1]: e.append('0x%xu'%(int(m[1],16)&0xffffffff))
    if m[2]:
        p=[x.strip() for x in m[2].split(',')]
        if p[0]: e.append('r[%d]'%R[p[0][1:]])
        if len(p)>1 and p[1]:
            if p[1][1:] not in R and p[1]!='%eiz': raise No('idx')
            if p[1]!='%eiz': e.append('r[%d]*%su'%(R[p[1][1:]],p[2] if len(p)>2 else '1'))
    return '(u32)('+'+'.join(e)+')'
def get(o,b):
    if o.startswith('%fs:'): return 'L%d(%s)'%(b,ea(o))
    if o[0]=='$': return '0x%xu'%(int(o[1:],16)&((1<<b)-1))
    if o[0]=='%':
        n=o[1:]
        if b==32 and n in R: return 'r[%d]'%R[n]
        if b==16 and n in R16: return '(u32)(u16)r[%d]'%R16[n]
        if b==8 and n in R8: return '((r[%d]>>%d)&255u)'%R8[n]
        raise No('reg '+o)
    if o[0]=='*' or (':' in o and not o.startswith('%fs:')): raise No('op '+o)
    return 'L%d(%s)'%(b,ea(o))
def put(o,b,v):
    if o.startswith('%fs:'): return 'S%d(%s,%s);'%(b,ea(o),v)
    if o[0]=='%':
        n=o[1:]
        if b==32 and n in R: return 'r[%d]=%s;'%(R[n],v)
        if b==16 and n in R16: return 'r[{0}]=(r[{0}]&0xffff0000u)|((u32)({1})&0xffffu);'.format(R16[n],v)
        if b==8 and n in R8: a,s=R8[n]; return 'r[{0}]=(r[{0}]&~(255u<<{1}))|(((u32)({2})&255u)<<{1});'.format(a,s,v)
        raise No('reg '+o)
    if ':' in o and not o.startswith('%fs:'): raise No('seg')
    return 'S%d(%s,%s);'%(b,ea(o),v)
CC={'e':'zf','ne':'!zf','b':'cf','ae':'!cf','be':'(cf|zf)','a':'!(cf|zf)','s':'sf','ns':'!sf','l':'(sf!=of)','ge':'(sf==of)','le':'(zf|(sf!=of))','g':'!(zf|(sf!=of))','p':'pf','np':'!pf','o':'of','no':'!of'}
PLAIN={'nop':';','wait':';','emms':';',
  'lock':';',             # a prefix. Only one guest thread runs at a time, so plain operations are already atomic
  'stc':'cf=1;','clc':'cf=0;','cmc':'cf^=1;','lahf':'r[0]=(r[0]&~0xff00u)|((u32)(sf<<7|zf<<6|pf<<2|2|cf)<<8);',
  'cwtl':'r[0]=(u32)(i32)(i16)r[0];','cbtw':'r[0]=(r[0]&0xffff0000u)|((u32)(i32)(i8)r[0]&0xffffu);','cwtd':'r[2]=(r[2]&0xffff0000u)|(r[0]&0x8000u?0xffffu:0u);',
  'cld':'df=1;','std':'df=-1;','cpuid':'pk_cpuid(c);','rdtsc':'pk_rdtsc(c);','fxam':'FXAM;','pushfl':'r[4]-=4;S32(r[4],PUSHF);','popfl':'POPF(L32(r[4]));r[4]+=4;',
  'xlatb':'{u32 v=L8(r[3]+(r[0]&255u));r[0]=(r[0]&~255u)|v;}','pushal':'{u32 s=r[4];for(int i=0;i<8;i++)S32(s-4-4*i,i==4?s:r[i]);r[4]=s-32;}',
  'popal':'{u32 s=r[4];for(int i=0;i<8;i++)if(i!=4)r[i]=L32(s+28-4*i);r[4]=s+32;}'}
MMX=set('paddb paddw paddd psubb psubw psubd paddsb paddsw psubsb psubsw paddusw psubusw pmullw pmulhw pmaddwd pcmpgtw pcmpgtd pcmpeqb pcmpeqw pcmpeqd packssdw packsswb packuswb punpcklbw punpckhbw punpcklwd punpckhwd punpckldq punpckhdq pand por pxor pandn psllw pslld psllq psrlw psrld psrlq psraw psrad '
        'pcmpgtb paddusb psubusb pminub pmaxub pminsw pmaxsw pavgb pavgw pmulhuw paddq psubq pmuludq psadbw'.split())
def mmx(m,op):            # source first. The mm registers are c->mm[0..7]
    if m=='pshufw': return '%s=mm_pshufw(%s,%s);'%(mmreg(op[2]),mmsrc(op[1]),get(op[0],8))
    if m=='pinsrw': return '{u64 v=(u64)(%s)&0xffffu;int k=16*((%s)&3);%s=(%s&~(0xffffull<<k))|v<<k;}'%(get(op[1],32) if op[1][0]=='%' else get(op[1],16),get(op[0],8),mmreg(op[2]),mmreg(op[2]))
    if m=='pextrw': return put(op[2],32,'(u32)(%s>>16*((%s)&3)&0xffffu)'%(mmreg(op[1]),get(op[0],8)))
    if m=='pmovmskb': return put(op[1],32,'pk_mask8(%s)'%mmreg(op[0]))
    if m=='movntq': m='movq'
    if m=='maskmovq': return '{u64 v=%s,k=%s;for(int i=0;i<8;i++)if(k>>(8*i+7)&1)S8(r[7]+i,(u32)(v>>8*i)&255u);}'%(mmreg(op[1]),mmreg(op[0]))
    if len(op)!=2: raise No(m)
    reg=lambda x: re.match(r'%mm[0-7]$',x); mm=lambda x:'c->mm[%s]'%x[3]
    if m=='movd': return '%s=%s;'%(mm(op[1]),get(op[0],32)) if reg(op[1]) else put(op[1],32,'(u32)'+mm(op[0]))
    if m=='movq' and not reg(op[1]): return 'S64(%s,%s);'%(ea(op[1]),mm(op[0]))
    s=mm(op[0]) if reg(op[0]) else '%dull'%int(op[0][1:],16) if op[0][0]=='$' else 'L64(%s)'%ea(op[0])
    if m=='movq': return '%s=%s;'%(mm(op[1]),s)
    if m not in MMX: raise No(m)
    return '%s=mm_%s(%s,%s);'%(mm(op[1]),m,mm(op[1]),s)
def mmreg(x):
    if not re.match(r'%mm[0-7]$',x): raise No('mm '+x)
    return 'c->mm[%s]'%x[3]
def mmsrc(x): return mmreg(x) if x[0]=='%' else 'L64(%s)'%ea(x)
# ---- SSE. The functions are in sse.h: xm_name(destination, source)
ARITH=('add','sub','mul','div','min','max','sqrt'); CMPS=('eq','lt','le','unord','neq','nlt','nle','ord')
XSIZE={}        # name -> bytes that the instruction reads
for n in ARITH+tuple('cmp'+x for x in CMPS):
    for k,b in (('ps',16),('pd',16),('ss',4),('sd',8)): XSIZE[n+k]=b
XSIZE.update({'rcpps':16,'rcpss':4,'rsqrtps':16,'rsqrtss':4,'unpcklps':16,'unpckhps':16,'unpcklpd':16,'unpckhpd':16,'cvtss2sd':4,'cvtsd2ss':8,'cvtps2pd':8,
  'cvtpd2ps':16,'cvtdq2ps':16,'cvtdq2pd':8,'cvttps2dq':16,'cvttpd2dq':16,'shufps':16,'shufpd':16,'pshufd':16,'pshuflw':16,'pshufhw':16})
MOV16=set('movaps movups movapd movupd movdqa movdqu movntps movntpd movntdq'.split())
def xreg(x):
    if not re.match(r'%xmm[0-7]$',x): raise No('xmm '+x)
    return 'c->xm[%s]'%x[4]
def isx(x): return x.startswith('%xmm')
def ismem(x): return x[0] not in '%$' or x.startswith('%fs:')
def xsrc(x,n):
    if isx(x): return xreg(x)
    if not ismem(x): raise No('operand '+x)
    return {16:'pk_x128(%s)',8:'pk_x64(L64(%s))',4:'pk_x32(L32(%s))'}[n]%ea(x)
def sse(m,op):
    s,d=op[-2:] if len(op)>1 else ('',''); two=lambda f,n: '%s=xm_%s(%s,%s);'%(xreg(d),f,xreg(d),xsrc(s,n))
    if m in MOV16: return '%s=%s;'%(xreg(d),xsrc(s,16)) if isx(d) else 'S128(%s,%s);'%(ea(d),xreg(s))
    if m in ('movss','movsd'):
        n=4 if m=='movss' else 8
        if not isx(d): return 'S32(%s,%s.u[0]);'%(ea(d),xreg(s)) if n==4 else 'S64(%s,%s.q[0]);'%(ea(d),xreg(s))
        return two('movss' if n==4 else 'movlow',n) if isx(s) else '%s=%s;'%(xreg(d),xsrc(s,n))
    if m in ('movlps','movlpd','movhps','movhpd'):
        if isx(d) and isx(s): raise No(m)
        return two('movhigh' if m[3]=='h' else 'movlow',8) if isx(d) else 'S64(%s,%s.q[%d]);'%(ea(d),xreg(s),m[3]=='h')
    if m=='movlhps' or m=='punpcklqdq': return two('unpcklpd',16)
    if m=='punpckhqdq': return two('unpckhpd',16)
    if m=='movhlps': return two('movhlps',16)
    if m=='movd': return '%s=pk_x32(%s);'%(xreg(d),get(s,32)) if isx(d) else put(d,32,xreg(s)+'.u[0]')
    if m=='movq': return ('%s=pk_x64(%s.q[0]);'%(xreg(d),xreg(s)) if isx(s) else '%s=%s;'%(xreg(d),xsrc(s,8))) if isx(d) else 'S64(%s,%s.q[0]);'%(ea(d),xreg(s))
    if m=='movq2dq': return '%s=pk_x64(%s);'%(xreg(d),mmreg(s))
    if m=='movdq2q': return '%s=%s.q[0];'%(mmreg(d),xreg(s))
    if m in ('movmskps','movmskpd'): return put(d,32,'pk_%s(%s)'%(m,xreg(s)))
    if m=='pmovmskb': return put(d,32,'pk_mask8({0}.q[0])|pk_mask8({0}.q[1])<<8'.format(xreg(s)))
    if m in ('comiss','ucomiss'): return 'XCOMI(%s.f[0],%s.f[0])'%(xreg(d),xsrc(s,4))
    if m in ('comisd','ucomisd'): return 'XCOMI(%s.d[0],%s.d[0])'%(xreg(d),xsrc(s,8))
    if m in ('andps','andpd','andnps','andnpd','orps','orpd','xorps','xorpd'): return two(m[:-2],16)
    if m in ('pand','pandn','por','pxor'): return two(m[1:],16)
    k=re.match(r'cvtsi2s([sd])l?$',m)
    if k: return '%s=xm_cvtsi2s%s(%s,pk_x32(%s));'%(xreg(d),k[1],xreg(d),get(s,32))
    k=re.match(r'cvt(t?)s([sd])2sil?$',m)
    if k: return put(d,32,'(u32)pk_cvt%s(%s%s.%s[0])'%(k[1],'' if k[1] else 'c->mxcsr,',xsrc(s,4 if k[2]=='s' else 8),'f' if k[2]=='s' else 'd'))
    if m in ('cvtps2dq','cvtpd2dq'): return '%s=xm_%s(%s,c->mxcsr);'%(xreg(d),m,xsrc(s,16))
    if m=='cvtpi2ps': return '%s=xm_cvtpi2ps(%s,pk_x64(%s));'%(xreg(d),xreg(d),mmsrc(s))
    if m in ('cvtps2pi','cvttps2pi'):
        f='pk_cvt(c->mxcsr,v.f[%d])' if m=='cvtps2pi' else 'pk_cvtt(v.f[%d])'
        return '{XM v=%s;%s=(u64)(u32)%s|(u64)(u32)%s<<32;}'%(xsrc(s,8),mmreg(d),f%0,f%1)
    if m in ('shufps','shufpd','pshufd','pshuflw','pshufhw'): return '%s=xm_%s(%s,%s,%s);'%(xreg(d),m,xreg(d),xsrc(s,16),get(op[0],8))
    if m=='pinsrw': return '%s=xm_pinsrw(%s,pk_x32(%s),%s);'%(xreg(d),xreg(d),get(s,32) if s[0]=='%' else get(s,16),get(op[0],8))
    if m=='pextrw': return put(d,32,'(u32)%s.W[(%s)&7]'%(xreg(s),get(op[0],8)))
    if m in ('pslldq','psrldq'): return '%s=xm_%s(%s,%s);'%(xreg(d),m,xreg(d),get(s,8))
    if m in XSIZE: return two(m,XSIZE[m])
    if m in MMX:                         # the MMX instructions on 16 bytes: twice their work on 8
        a=xreg(d); k='u64 n=%s,'%get(s,8) if s[0]=='$' else 'XM b=%s;u64 '%xsrc(s,16)
        if s[0]=='$' or m[:4] in ('psll','psrl','psra'): x='mm_{0}({1}.q[0],n)','mm_{0}({1}.q[1],n)'; k+='' if s[0]=='$' else 'n=b.q[0],'
        elif m.startswith('pack'): x='mm_{0}({1}.q[0],{1}.q[1])','mm_{0}(b.q[0],b.q[1])'
        elif m.startswith('punpckl'): x='mm_{0}({1}.q[0],b.q[0])','mm_%s({1}.q[0],b.q[0])'%m.replace('ckl','ckh')
        elif m.startswith('punpckh'): x='mm_%s({1}.q[1],b.q[1])'%m.replace('ckh','ckl'),'mm_{0}({1}.q[1],b.q[1])'
        else: x='mm_{0}({1}.q[0],b.q[0])','mm_{0}({1}.q[1],b.q[1])'
        return ('{'+k+'x='+x[0].format(m,a)+',y='+x[1].format(m,a)+';').replace(',x=',',x=')+'%s.q[0]=x;%s.q[1]=y;}'%(a,a)
    raise No(m)
SIZEREG={8:'%al',16:'%ax',32:'%eax'}
def str_op(k,b,rp,repne):
    n=b//8; reg=SIZEREG[b]
    if k=='movs': body='{u32 v=L%d(r[6]);S%d(r[7],v);r[6]+=%d*df;r[7]+=%d*df;'%(b,b,n,n)
    elif k=='stos': body='{S%d(r[7],%s);r[7]+=%d*df;'%(b,get(reg,b),n)
    elif k=='lods': body='{%sr[6]+=%d*df;'%(put(reg,b,'L%d(r[6])'%b),n)
    elif k=='scas': body='{u32 v;SUBF(%s,L%d(r[7]),0u,v,%d)r[7]+=%d*df;'%(get(reg,b),b,b,n)
    else: body='{u32 v;SUBF(L%d(r[6]),L%d(r[7]),0u,v,%d)r[6]+=%d*df;r[7]+=%d*df;'%(b,b,b,n,n)
    if rp:
        if k in ('scas','cmps'): return 'while(r[1]){%s r[1]--;if(%s)break;}'%(body[1:],'zf' if repne else '!zf')
        return 'while(r[1]){%s r[1]--;}'%body[1:]
    return body+'}'
X1={'ftst':'FTST;','fld1':'PUSH(1.0);','fldz':'PUSH(0.0);','fldpi':'PUSH(3.14159265358979323846);','fchs':'ST(0)=-ST(0);','fabs':'ST(0)=fabs(ST(0));','fsqrt':'ST(0)=pk_fp(c,sqrt(ST(0)));','fsin':'TRIG(ST(0)=pk_sin(x);)','fcos':'TRIG(ST(0)=pk_cos(x);)','fptan':'TRIG(ST(0)=pk_sin(x)/pk_cos(x);PUSH(x-x==0?1.0:NAN);)','fpatan':'ST(1)=atan2(ST(1),ST(0));POP;','fsincos':'TRIG(ST(0)=pk_sin(x);PUSH(pk_cos(x));)','frndint':'ST(0)=pk_round(c,ST(0));','fscale':'ST(0)=pk_scale(ST(0),ST(1));','f2xm1':'ST(0)=expm1(ST(0)*0.693147180559945309417232121458176568);','fyl2x':'ST(1)=ST(1)*log2(ST(0));POP;','fldl2e':'PUSH(1.44269504088896340735992468100189214);','fldlg2':'PUSH(0.301029995663981195213738894724493027);','fldln2':'PUSH(0.693147180559945309417232121458176568);','fnclex':';'}
def sti(o): return int(o[4]) if o.startswith('%st(') else 0
def ins(a,m,o,labels):
    o=re.sub(r'%[cdes]s:(?!\(%[es]?[sd]i\))','',o)   # these segments are flat
    op=split(o); t=re.match(r'0x([0-9a-f]+)$',o)
    if m in PLAIN: return PLAIN[m]
    if '%xmm' in o or re.match(r'cvtt?(s[sd]2si|ps2pi)',m): return sse(m,op)     # the conversions may read memory and write a normal register
    if '%mm' in o: return mmx(m,op)
    if m=='movntil': m='movl'
    if m.startswith('nop') or m.startswith('prefetch') or m in ('sfence','lfence','mfence'): return ';'
    if m=='ldmxcsr': return 'c->mxcsr=%s;'%get(o,32)
    if m=='stmxcsr': return put(o,32,'c->mxcsr')
    k=re.match(r'(cmpxchg|xadd)([bwl])$',m)
    if k:
        b=BITS[k[2]]; A=ea(op[1]) if ismem(op[1]) else ''; x='L%d(t)'%b if A else get(op[1],b); w=lambda v: 'S%d(t,%s);'%(b,v) if A else put(op[1],b,v)
        pre='{u32 t=%s,'%(A or '0'); q=get(op[0],b)
        if k[1]=='xadd': return pre+'x=%s,y=%s,v;ADDF(x,y,0u,v,%d)%s%s}'%(x,q,b,put(op[0],b,'x'),w('v'))
        return pre+'x=%s,y=%s,v;SUBF(%s,x,0u,v,%d)if(zf){%s}else{%s}}'%(x,q,get(SIZEREG[b],b),b,w('y'),put(SIZEREG[b],b,'x'))
    if m=='cmpxchg8b': return '{u32 t=%s;u64 x=L64(t);zf=x==((u64)r[2]<<32|r[0]);if(zf)S64(t,(u64)r[1]<<32|r[3]);else{r[0]=(u32)x;r[2]=(u32)(x>>32);}}'%ea(o)
    k=re.match(r'fisttp(s|ll?)$',m)
    if k: return '{double x=ST(0);S%s(%s,(u%s)pk_cvtt%s(x));POP;}'%(('32',ea(o),'32','') if k[1]=='l' else ('16',ea(o),'32','16') if k[1]=='s' else ('64',ea(o),'64','64'))
    if m in('jmp','jmpl'):
        if t:
            b=int(t[1],16); return '{%s(c);goto END;}'%fname(b) if tail(b) else 'goto L_%x;'%b
        if a in D['tables']:
            return 'switch(L32(%s)){%sdefault:pk_trap(WHY_POINTER,0x%xu);}'%(ea(o[1:]),''.join('case 0x%xu:goto L_%x;'%(x,x) for x in cases(a)),a)
        k=slot(o)
        return 'pk_import(c,0x%xu);goto END;'%k if k else '{u32 t=%s;pk_call(c,t);goto END;}'%get(o[1:],32)
    if m in ('jecxz','jcxz','jrcxz'):
        if not t: raise No(m)
        b=int(t[1],16); cond='(r[1]&0xffff)==0' if m=='jcxz' else 'r[1]==0'
        return 'if(%s){%s(c);goto END;}'%(cond,fname(b)) if tail(b) else 'if(%s) goto L_%x;'%(cond,b)
    if m in ('loop','loope','loopne'):
        if not t: raise No(m)
        b=int(t[1],16); w='{r[1]--;if(r[1]%s)'%{'loop':'','loope':'&&zf','loopne':'&&!zf'}[m]
        return w+'{%s(c);goto END;}}'%fname(b) if tail(b) else w+' goto L_%x;}'%b
    if m[0]=='j':
        if m[1:] not in CC or not t: raise No(m)
        b=int(t[1],16)
        return 'if(%s){%s(c);goto END;}'%(CC[m[1:]],fname(b)) if tail(b) else 'if(%s) goto L_%x;'%(CC[m[1:]],b)
    if m=='retl': return 'c->ra=L32(r[4]);r[4]+=%du; goto END;'%(4+(int(o[1:],16) if o else 0))
    if m=='calll':
        P='r[4]-=4;S32(r[4],0x%xu);'%nxt[a]
        if t:
            b=int(t[1],16)
            if (a,b) in RUNTIME_CALLS: return '{%s%s(c);BACK(0x%xu)}'%(P,RUNTIME_CALLS[(a,b)],nxt[a])
            return '{%s%s(c);BACK(0x%xu)}'%(P,fname(b),nxt[a]) if b in FN else 'pk_trap(WHY_UNTRANSLATED,0x%xu);'%b
        k=slot(o)
        return '{%spk_import(c,0x%xu);}'%(P,k) if k else '{u32 t=%s;%spk_call(c,t);BACK(0x%xu)}'%(get(o[1:],32),P,nxt[a])
    if m=='int' and o=='$0x6': return 'pk_trap(WHY_UNTRANSLATED,0x%xu);'%a   # compilers put it where nothing should ever go
    if m=='int3': return 'pk_trap(WHY_UNTRANSLATED,0x%xu);'%a
    if m=='leave': return 'r[4]=r[5];r[5]=L32(r[4]);r[4]+=4;'
    if m=='cltd': return 'r[2]=(u32)((i32)r[0]>>31);'
    if m=='pushl':
        return '{u32 v=0;r[4]-=4;S32(r[4],v);}' if op[0] in ('%ds','%es') else '{u32 v=%s;r[4]-=4;S32(r[4],v);}'%get(op[0],32)
    if m=='popl':
        return '{u32 v=L32(r[4]);r[4]+=4;%s}'%(';' if op[0] in ('%ds','%es') else put(op[0],32,'v'))
    if m in ('rep','repne'):
        p=o.split(None,1); im=p[0]; k=re.match(r'(movs|stos|lods|scas|cmps)([bwl])$',im)
        if not k: raise No(im)
        return str_op(k[1],BITS[k[2]],True,m=='repne')
    k=re.match(r'(movs|stos|lods|scas|cmps)([bwl])$',m)
    if k: return str_op(k[1],BITS[k[2]],False,False)
    if m=='leal': return put(op[1],32,ea(op[0]))
    k=re.match(r'(movs|movz)([bw])([wl])$',m)
    if k and len(op)==2:
        s=get(op[0],BITS[k[2]]); return put(op[1],BITS[k[3]],'(u32)(i32)(i%d)(%s)'%(BITS[k[2]],s) if k[1]=='movs' else s)
    k=re.match(r'(mov|add|sub|and|or|xor|cmp|test|adc|sbb)([bwl])$',m)
    if k and len(op)==2:
        b=BITS[k[2]];s,d=get(op[0],b),get(op[1],b);f=k[1]
        if f=='mov': return put(op[1],b,s)
        if f in('and','or','xor','test'):
            return '{u32 v=(%s)%s(%s);LOGIC(v,%d)%s}'%(d,{'and':'&','test':'&','or':'|','xor':'^'}[f],s,b,'' if f=='test' else put(op[1],b,'v'))
        cin='(u32)cf' if f in('adc','sbb') else '0u'
        return '{u32 x=%s,y=%s,v;%s(x,y,%s,v,%d)%s}'%(d,s,'ADDF' if f in('add','adc') else 'SUBF',cin,b,'' if f=='cmp' else put(op[1],b,'v'))
    k=re.match(r'(inc|dec|neg|not)([bwl])$',m)
    if k:
        b=BITS[k[2]];d=get(op[0],b)
        if k[1]=='not': return put(op[0],b,'~(%s)'%d)
        if k[1]=='neg': return '{u32 y=%s,v;SUBF(0u,y,0u,v,%d)%s}'%(d,b,put(op[0],b,'v'))
        return '{int sc=cf;u32 x=%s,v;%s(x,1u,0u,v,%d)cf=sc;%s}'%(d,'ADDF' if k[1]=='inc' else 'SUBF',b,put(op[0],b,'v'))
    k=re.match(r'(shl|shr|sar)([bwl])$',m)
    if k:
        b=BITS[k[2]]; n,dd=(op if len(op)==2 else ('$0x1',op[0])); return '{u32 x=%s,n=(%s)&31u,v;if(n){%s(x,n,v,%d)%s}}'%(get(dd,b),get(n,8),k[1].upper()+'F',b,put(dd,b,'v'))
    if m in ('imulb','mulb'):
        x=get(op[0],8)
        if m=='imulb': return '{i32 p=(i32)(i8)(r[0]&255u)*(i32)(i8)(%s);cf=of=(p!=(i32)(i8)p);%s}'%(x,put('%ax',16,'(u32)p'))
        return '{u32 p=(r[0]&255u)*(%s);cf=of=(p>255u);%s}'%(x,put('%ax',16,'p'))
    if m in ('imull','imulw') and len(op)>1:
        b=32 if m=='imull' else 16; s=get(op[0],b);q=get(op[1],b);d=op[-1]
        if b==32: return '{i64 p=(i64)(i32)(%s)*(i64)(i32)(%s);cf=of=(p!=(i32)p);%s}'%(s,q,put(d,32,'(u32)p'))
        return '{i32 p=(i32)(i16)(%s)*(i32)(i16)(%s);cf=of=(p!=(i16)p);%s}'%(s,q,put(d,16,'(u32)p'))
    if m in('mull','imull'): 
        c='(u64)' if m=='mull' else '(u64)(i64)(i32)'; return '{u64 p=%sr[0]*%s(%s);r[0]=(u32)p;r[2]=(u32)(p>>32);cf=of=%s;}'%(c,c,get(op[0],32),'r[2]!=0' if m=='mull' else '((i64)p!=(i32)p)')
    if m=='divl': return '{u32 q=%s;u64 n=((u64)r[2]<<32)|r[0];if(!q||n/q>0xffffffffu)TRAP;r[0]=(u32)(n/q);r[2]=(u32)(n%%q);}'%get(op[0],32)
    k=re.match(r'(i?)(mul|div)([bw])$',m)
    if k and len(op)==1:
        x=get(op[0],BITS[k[3]])
        if k[2]=='mul':     # byte multiplies are done above: this is dx:ax
            t,u=('i32','(i32)(i16)') if k[1] else ('u32','')
            return '{%s p=%s(r[0]&0xffffu)*%s(%s);cf=of=%s;%s%s}'%(t,u,u,x,'(p!=(i16)p)' if k[1] else '(p>0xffffu)',put('%ax',16,'(u32)p'),put('%dx',16,'(u32)p>>16'))
        if k[3]=='b':
            if k[1]: return '{i32 q=(i8)%s,n=(i16)r[0];if(!q||n/q!=(i8)(n/q))TRAP;%s}'%(x,put('%ax',16,'((u32)(n%q)&255u)<<8|((u32)(n/q)&255u)'))
            return '{u32 q=%s,n=r[0]&0xffffu;if(!q||n/q>255u)TRAP;%s}'%(x,put('%ax',16,'(n%q)<<8|(n/q)'))
        ax,dx=put('%ax',16,'(u32)(n/q)'),put('%dx',16,'(u32)(n%q)')
        if k[1]: return '{i64 q=(i16)%s,n=(i32)((r[2]<<16)|(r[0]&0xffffu));if(!q||n/q!=(i16)(n/q))TRAP;%s%s}'%(x,ax,dx)
        return '{u32 q=%s,n=(r[2]<<16)|(r[0]&0xffffu);if(!q||n/q>0xffffu)TRAP;%s%s}'%(x,ax,dx)
    if m=='idivl': return '{i64 q=(i32)%s;i64 n=(i64)(((u64)r[2]<<32)|r[0]);if(!q||n/q!=(i32)(n/q))TRAP;r[0]=(u32)(n/q);r[2]=(u32)(n%%q);}'%get(op[0],32)
    if m.startswith('set'): return put(op[0],8,'(%s)?1u:0u'%CC[m[3:]]) if m[3:] in CC else (_ for _ in ()).throw(No(m))
    if m=='sahf': return 'sf=(r[0]>>15)&1;zf=(r[0]>>14)&1;pf=(r[0]>>10)&1;cf=(r[0]>>8)&1;'
    k=re.match(r'xchg([bwl])$',m)
    if k and len(op)==2:
        b=BITS[k[1]]
        if op[1][0]!='%': return '{u32 a=%s,x=%s,y=L%d(a);%sS%d(a,x);}'%(ea(op[1]),get(op[0],b),b,put(op[0],b,'y'),b)   # the address may use the register
        return '{u32 x=%s,y=%s;%s%s}'%(get(op[0],b),get(op[1],b),put(op[0],b,'y'),put(op[1],b,'x'))
    k=re.match(r'sh([lr])d([wl])$',m)
    if k and len(op)==3:
        b=BITS[k[2]]; x=get(op[2],b); y=get(op[1],b); n=get(op[0],8)
        if k[1]=='l': return '{u32 x=%s,y=%s,n=(%s)&31u,v;if(n&&n<%d){u64 t=((u64)x<<n)|((u64)y>>(%d-n));v=(u32)t&MSK(%d);cf=(x>>(%d-n))&1;of=((v>>(%d-1))&1)^cf;ZSP(v,%d)%s}}'%(x,y,n,b if b==32 else b+1,b,b,b,b,b,put(op[2],b,'v'))
        return '{u32 x=%s,y=%s,n=(%s)&31u,v;if(n&&n<%d){u64 t=((u64)x>>n)|((u64)y<<(%d-n));v=(u32)t&MSK(%d);cf=(x>>(n-1))&1;of=((x>>(%d-1))&1)^((v>>(%d-1))&1);ZSP(v,%d)%s}}'%(x,y,n,b if b==32 else b+1,b,b,b,b,b,put(op[2],b,'v'))
    if m=='bswapl': return put(op[0],32,'__builtin_bswap32(%s)'%get(op[0],32))
    if m=='ffree': return 'FFREE(%d);'%sti(op[0])
    if m in ('fnsave','frstor'): return 'pk_fnsave(c,%s,FSW);'%ea(op[0]) if m=='fnsave' else 'pk_frstor(c,%s);'%ea(op[0])
    k=re.match(r'(rol|ror|rcl)([bwl])$',m)
    if k:
        b=BITS[k[2]]; n,dd=(op if len(op)==2 else ('$0x1',op[0])); x,n=get(dd,b),get(n,8); w=put(dd,b,'x')
        if k[1]=='rcl': return '{u32 x=%s,n=(%s)&31u;if(n){while(n--){int nc=(x>>(%d-1))&1;x=((x<<1)|(u32)cf)&MSK(%d);cf=nc;}of=((x>>(%d-1))&1)^cf;%s}}'%(x,n,b,b,b,w)
        go,back,fl=('<<','>>','cf=x&1;of=((x>>(%d-1))&1)^cf;'%b) if k[1]=='rol' else ('>>','<<','cf=(x>>(%d-1))&1;of=cf^((x>>(%d-2))&1);'%(b,b))
        return '{u32 x=%s,n=(%s)&31u;if(n){u32 s=n&%du;if(s)x=((x%ss)|(x%s(%d-s)))&MSK(%d);%s%s}}'%(x,n,b-1,go,back,b,b,fl,w)
    k=re.match(r'(bt|bts|btr|btc)([wl])$',m)
    if k and len(op)==2:
        b=BITS[k[2]]; idx=get(op[0],b); upd={'bt':'','bts':'v|=bit;','btr':'v&=~bit;','btc':'v^=bit;'}[k[1]]
        if op[1][0]!='%' and op[0][0]=='%':    # a bit string in memory: the register index reaches beyond the operand
            return '{i32 i=(i%d)(%s);u32 a=%s+(u32)((i>>%d)*%d),v=L%d(a),bit=1u<<(i&%d);cf=(v&bit)!=0;%s%s}'%(b,idx,ea(op[1]),5 if b==32 else 4,b//8,b,b-1,upd,'S%d(a,v);'%b if upd else '')
        return '{u32 v=%s,bit=1u<<((%s)&%du);cf=(v&bit)!=0;%s%s}'%(get(op[1],b),idx,b-1,upd,put(op[1],b,'v') if upd else '')
    k=re.match(r'bs([fr])([wl])$',m)
    if k and len(op)==2:
        b=BITS[k[2]]
        return '{u32 x=%s;zf=!x;if(x)%s}'%(get(op[0],b),put(op[1],b,'(u32)__builtin_ctz(x)' if k[1]=='f' else '(u32)(31-__builtin_clz(x))'))
    k=re.match(r'rcr([bwl])$',m)
    if k:
        b=BITS[k[1]]; n,dd=(op if len(op)==2 else ('$0x1',op[0]))
        return '{u32 x=%s,n=(%s)&31u;int c=cf;if(n){while(n--){int nc=x&1;x=(x>>1)|((u32)c<<(%d-1));c=nc;}x&=MSK(%d);cf=c;of=((x>>(%d-1))^(x>>(%d-2)))&1;%s}}'%(get(dd,b),get(n,8),b,b,b,b,put(dd,b,'x'))
    k=re.match(r'cmov(\w+)([bwl])$',m)
    if k and k[1] in CC and len(op)==2:
        b=BITS[k[2]]
        return '{u32 v=%s;if(%s)%s}'%(get(op[0],b),CC[k[1]],put(op[1],b,'v'))
    # ---- x87
    if m in X1: return X1[m]
    if m=='fnstsw': return put(op[0],16,'FSW')
    if m=='fnstcw': return put(op[0],16,'(u32)c->cw')
    if m=='fldcw': return 'c->cw=(u16)%s;'%get(op[0],16)
    if m=='fxch': return '{double t=ST(0);ST(0)=ST(%d);ST(%d)=t;}'%((sti(op[0]) if op else 1,)*2)
    if m=='fld': return '{double t=ST(%d);PUSH(t);}'%sti(op[0])
    if m in('flds','fldl'): return 'PUSH(F%d(%s));'%(32 if m=='flds' else 64,ea(op[0]))
    if m=='fldt': return 'PUSH(F80(%s));'%ea(op[0])
    if m in('fstp','fst'): return 'ST(%d)=ST(0);%s'%(sti(op[0]),'POP;' if m=='fstp' else '')
    if m=='fstpt': return 'SF80(%s,ST(0));POP;'%ea(op[0])
    k=re.match(r'fst(p?)([sl])$',m)
    if k: return ('SF32(%s,pk_f32(c,ST(0)));%s' if k[2]=='s' else 'SF64(%s,ST(0));%s')%(ea(op[0]),'POP;' if k[1] else '')
    if m in('fildl','fildll','filds'): return 'PUSH((double)%s);'%{'fildl':'(i32)L32(%s)','fildll':'(i64)L64(%s)','filds':'(i16)L16(%s)'}[m]%ea(op[0])
    if m in('fistpl','fistl'): return 'S32(%s,(u32)TOI32(ST(0)));%s'%(ea(op[0]),'POP;' if 'p' in m else '')
    if m in('fistps','fists'): return 'S16(%s,(u32)toi16(c,ST(0)));%s'%(ea(op[0]),'POP;' if 'p' in m else '')
    if m=='fnstenv': return 'pk_fnstenv(c,%s,FSW);'%ea(op[0])
    if m=='fldenv': return '{u32 a=%s,w=L16(a+4);c->cw=L16(a);c0=w>>8&1;c1=w>>9&1;c2=w>>10&1;c3=w>>14&1;}'%ea(op[0])
    if m=='fistpll': return 'S64(%s,(u64)TOI64(ST(0)));POP;'%ea(op[0])
    if m=='fcompp': return 'FCMP(ST(0),ST(1));POP;POP;'
    if m=='fucompp': return 'FCMP(ST(0),ST(1));POP;POP;'
    k=re.match(r'fu?com(p?)i$',m)     # straight to the CPU flags; the x87 ones stay as they are
    if k: return '{double x_=ST(0),y_=ST(%d);pf=isnan(x_)||isnan(y_);cf=pf||x_<y_;zf=pf||x_==y_;of=sf=0;%s}'%(sti(op[0]),'POP;' if k[1] else '')
    k=re.match(r'fu?com(p?)([sl]?)$',m)
    if k: return 'FCMP(ST(0),%s);%s'%('F%d(%s)'%(32 if k[2]=='s' else 64,ea(op[0])) if k[2] else 'ST(%d)'%(sti(op[0]) if op else 1),'POP;' if k[1] else '')
    ex={'add':'{0}+{1}','mul':'{0}*{1}','sub':'{0}-{1}','subr':'{1}-{0}','div':'{0}/{1}','divr':'{1}/{0}'}
    k=re.match(r'fi(add|mul|subr|sub|divr|div)([sl])$',m)
    if k: return 'ST(0)=pk_fp(c,'+ex[k[1]].format('ST(0)','(double)(%s)L%d(%s)'%(('i32',32,ea(op[0])) if k[2]=='l' else ('i16',16,ea(op[0]))))+');'
    k=re.match(r'f(add|mul|subr|sub|divr|div)([slp]?)$',m)
    if k:
        f=k[1]
        if k[2] in('s','l') and k[2]: return 'ST(0)=pk_fp(c,'+ex[f].format('ST(0)','F%d(%s)'%(32 if k[2]=='s' else 64,ea(op[0])))+');'
        if len(op)==1: op=['%st',op[0]] if k[2]=='p' else [op[0],'%st']
        if not op: op=['%st','%st(1)']
        s,d=sti(op[0]),sti(op[1])
        if k[2]=='p' or d!=0:   # AT&T swaps sub/subr and div/divr when the destination is st(i)
            f={'sub':'subr','subr':'sub','div':'divr','divr':'div'}.get(f,f)
        return 'ST(%d)=pk_fp(c,%s);%s'%(d,ex[f].format('ST(%d)'%d,'ST(%d)'%s),'POP;' if k[2]=='p' else '')
    if m=='fprem': return '{int q=pk_quo(ST(0),ST(1));c0=q>>2;c3=(q>>1)&1;c2=0;ST(0)=fmod(ST(0),ST(1));}'
    raise No(m)
USED={}
def ours(a,t):
    if a not in OURS: return t
    k,name=OURS[a]; new,n=re.subn(r'F(32|64)\(\(u32\)\(0x%xu\)\)'%k,name+'()',t); USED[name]='double'
    if not n: new,n=re.subn(r'\b0x%xu'%k,name+'()',t); USED[name]='u32'
    if n!=1: sys.exit('hook at %x: the number %x is there %d times'%(a,k,n))
    return new
def fname(a): return '%sf_%x'%(PREFIX,a)
def slot(o):
    k=re.match(r'\*0x([0-9a-f]+)$',o); k=int(k[1],16) if k else 0
    return k if IMPORT_LO<=k<IMPORT_HI else 0
def tail(b): return FN.get(b)=='call' and b!=CUR
def cases(a): return sorted({x for x in D['tables'][a] if x not in D['bad']})
def gap(a): return 'pk_trap(WHY_UNTRANSLATED,0x%xu);'%D['gaps'][a] if a in D.get('gaps',()) else ''   # unknown bytes follow: stop there
def func(f):
    global CUR; CUR=f
    seen=set();todo=[f];lab=set()
    while todo:
        a=todo.pop()
        while a not in seen:
            if a not in I: raise No('badaddr')
            seen.add(a);m,o=I[a];t=re.match(r'0x([0-9a-f]+)$',o)
            if m in('jmp','jmpl'):
                if not t:
                    if a in D['tables']: lab.update(cases(a)); todo+=cases(a)
                    break
                if tail(int(t[1],16)): break
                a=int(t[1],16);lab.add(a);continue
            if m[0]=='j':
                if not t: raise No(m)
                b=int(t[1],16)
                if not tail(b): lab.add(b);todo.append(b)
            if m in ('loop','loope','loopne'):
                if not t: raise No(m)
                b=int(t[1],16)
                if not tail(b): lab.add(b);todo.append(b)
            if m in('retl','int3'): break
            a=nxt.get(a,0)
        if len(seen)>60000: raise No('big')
    out=[];S=sorted(seen)
    out.append('void %s(C*restrict c){ int cf=0,zf=0,sf=0,of=0,pf=0,c0=0,c1=0,c2=0,c3=0,df=1; goto L_%x;'%(fname(f),f)); lab.add(f)
    for i,a in enumerate(S):
        if a in lab: out.append('L_%x: BUDGET;'%a)
        m,o=I[a];out.append(' '+ours(a,ins(a,m,o,lab))+gap(a))
        n=nxt.get(a)
        if m not in('jmp','jmpl','retl','int3') and (i+1>=len(S) or S[i+1]!=n): out.append(' goto L_%x;'%n);lab.add(n)
    # second pass so every late label exists
    txt=[];
    for l in out: txt.append(l)
    have={x[2:x.index(':')] for x in txt if x.startswith('L_')}
    need={'%x'%x for x in lab}-have
    if need:
        txt=[out[0]]
        for i,a in enumerate(S):
            if a in lab: txt.append('L_%x: BUDGET;'%a)
            m,o=I[a];txt.append(' '+ours(a,ins(a,m,o,lab))+gap(a));n=nxt.get(a)
            if m not in('jmp','jmpl','retl','int3') and (i+1>=len(S) or S[i+1]!=n): txt.append(' goto L_%x;'%n)
    txt.append('END:(void)cf;(void)zf;(void)sf;(void)of;(void)pf;(void)c0;(void)c1;(void)df;(void)c2;(void)c3;return;}')
    return own_registers('\n'.join(txt)),len(S)
# A function keeps the registers that it uses in variables of its own, which the compiler can hold in the Mac's registers. They go back into C (PUT) before every
# call and at the end, and come from there (GET) at the start and after a call.
CALL=re.compile(r'((?:pk_call|pk_import|pk_cpuid|pk_rdtsc|NAMES)\(c(?:,[^;]*)?\);)(goto END;)?')
WRITE=re.compile(r'\b(r|xr)\[(\d)\](?:\.\w+(?:\[\d\])?)?\s*(?:[-+*/|&^]|<<|>>)?=(?!=)')
def own_registers(t):
    t=t.replace('c->xm[','xr['); names='|'.join([r'\w*f_[0-9a-f]+']+[re.escape(n) for n in RUNTIME_CALLS.values()]); calls=re.compile(CALL.pattern.replace('NAMES',names))
    used={k:sorted(set(re.findall(r'\b%s\[(\d)\]'%k,t))) for k in ('r','xr')}; wrote={k:sorted({n for a,n in WRITE.findall(t) if a==k}) for k in ('r','xr')}
    for m in re.finditer(r'(.)\b(r|xr)\[(\d)\]',t):
        if m[1]=='&' and m.start()>0 and t[m.start()-1] in '(,=': raise SystemExit('the address of a register: '+t[m.start()-40:m.end()+20])
    get='GET%s'%''.join(' %s[%s]=c->%s[%s];'%(k,n,f,n) for k,f in (('r','r'),('xr','xm')) for n in used[k])
    put='PUT%s'%''.join(' c->%s[%s]=%s[%s];'%(f,n,k,n) for k,f in (('r','r'),('xr','xm')) for n in wrote[k])
    t=calls.sub(lambda m: '%s %s %s'%(put,m[1],'goto FIN;' if m[2] else get),t)
    head,rest=t.split('goto L_',1); assert head.count('{')==1
    t=head+('u32 r[8]; ' if used['r'] else '')+('XM xr[8]; ' if used['xr'] else '')+get+' goto L_'+rest
    return t.replace('\nEND:','\nEND: '+put+'\nFIN:')
def main():
    global D,I,nxt,FN,IMPORT_LO,IMPORT_HI,RUNTIME_CALLS,OURS,PREFIX
    ap=argparse.ArgumentParser(description='Translate decoded x86 code to C.'); ap.add_argument('pkl'); ap.add_argument('outdir')
    ap.add_argument('--table',default='pk'); ap.add_argument('--include',default='cpu.h'); ap.add_argument('--hooks'); ap.add_argument('--sse',action='store_true'); ap.add_argument('--moving',action='store_true',help='a module of modules.py: it may lie anywhere')
    A=ap.parse_args()
    D=pickle.load(open(A.pkl,'rb')); I,nxt,FN=D['ins'],D['nxt'],D['funcs']; IMPORT_LO,IMPORT_HI=D['import_lo'],D['import_hi']
    # hooks.json: {"site", "target", "name"}: this call goes to our own function. {"site", "constant", "name"}: here our function's value takes the
    # place of a number: of a float in the game's memory (double name(void)) or of one in the instruction (u32 name(void))
    if A.hooks:
        H=json.load(open(A.hooks)); RUNTIME_CALLS={(int(h['site'],16),int(h['target'],16)):h['name'] for h in H if 'target' in h}
        OURS={int(h['site'],16):(int(h['constant'],16),h['name']) for h in H if 'constant' in h}
    PREFIX='' if A.table=='pk' else A.table+'_'
    KIND={'entry':0,'call':1,'table':2,'imm':3}; PART=1<<30 if A.moving else 1500   # lines of C per file, roughly
    why=collections.Counter();n_ok=n_ins=0;parts=[[]];size=0;table=[]
    for f in sorted(FN):
        stub=0
        try: t,n=func(f);n_ok+=1;n_ins+=n
        except (No,KeyError,ValueError,IndexError) as e:
            why[str(e).split()[0] if isinstance(e,No) else type(e).__name__]+=1
            t='void %s(C*c){(void)c;pk_trap(WHY_UNTRANSLATED,0x%xu);}'%(fname(f),f);stub=1
        if size>PART: parts.append([]);size=0
        parts[-1].append(t);size+=t.count('\n');table.append('{0x%xu,%s,%d,%d}'%(f,fname(f),KIND[FN[f]],stub))
    if A.moving:     # MB: where the module lies now. A jump table holds places too; its cases are the pretended ones
        away=lambda t: re.sub(r'\b0x(7a[0-7][0-9a-f]{5})u',lambda k:'(MB+0x%xu)'%(int(k[1],16)-0x7a000000),t)
        still=lambda t: re.sub(r'case \(MB\+0x([0-9a-f]+)u\):goto (L_[0-9a-f]+);',r'case 0x\1u:goto \2;',t)
        parts=[[re.sub(r'switch\((L32\(.*?\))\)\{(case|default)',r'switch(\1-MB){\2',still(away(t))) for t in p] for p in parts]
        table=[re.sub(r'^\{0x(7a[0-7][0-9a-f]{5})u',lambda k:'{0x%xu'%(int(k[1],16)-0x7a000000),t) for t in table]
    out=A.outdir;os.makedirs(out,exist_ok=True)
    def write(name,text):     # only touch files that changed, so the build can skip the rest
        p=os.path.join(out,name)
        if not os.path.exists(p) or open(p).read()!=text: open(p,'w').write(text)
    for old in os.listdir(out):
        if old.startswith('part_') and old.endswith('.c') and int(old[5:-2])>=len(parts): os.remove(os.path.join(out,old))
    write('funcs.h',('#define PK_SSE 1\n' if A.sse else '#define PK_MMX 1\n' if D.get('mmx') else '') +'#include "%s"\n'%A.include+''.join('void %s(C*);\n'%n for n in sorted(set(RUNTIME_CALLS.values())))+''.join('%s %s(void);\n'%(t,n) for n,t in sorted(USED.items()))+''.join('void %s(C*);\n'%fname(f) for f in sorted(FN))+('extern u32 %s_base;\n#define MB %s_base\n'%(A.table,A.table) if A.moving else ''))
    for i,p in enumerate(parts): write('part_%03d.c'%i,'#include "funcs.h"\n'+'\n'.join(p)+'\n')
    write('table.c','#include "funcs.h"\nconst PkEntry %s_table[]={\n'%A.table+',\n'.join(table)+'};\nconst int %s_table_n=%d;\n'%(A.table,len(table))+('u32 %s_base;\n'%A.table if A.moving else ''))
    print('functions %d: translated %d (%d instructions), stubs %d'%(len(table),n_ok,n_ins,len(table)-n_ok)); print('stub reasons:',', '.join('%s %d'%x for x in why.most_common(25)))
if __name__=='__main__': main()
