import sys,os
src,out=sys.argv[1:3]
f=open(src,'rb')
BASE=0xB000
def off(b):
    # read-only package: one hash table per level
    r=b+b//0xaa+1
    if b>=0xaa: r+=b//0x70e4+1
    if b>=0x70e4: r+=1
    return BASE+r*0x1000
def rd(b): f.seek(off(b)); return f.read(0x1000)
ents=[]
for b in (0,1):
    d=rd(b)
    for i in range(64):
        e=d[i*64:i*64+64]; n=e[0x28]&0x3f
        if n: ents.append((e[:n].decode('latin1'),e[0x28]>>6,int.from_bytes(e[0x2f:0x32],'little'),int.from_bytes(e[0x32:0x34],'big'),int.from_bytes(e[0x34:0x38],'big')))
def path(i):
    n,_,_,p,_=ents[i]
    assert n not in ('','.','..') and '/' not in n and '\\' not in n
    return n if p==0xffff else os.path.join(path(p),n)
for i,(n,fl,st,p,sz) in enumerate(ents):
    q=os.path.join(out,path(i))
    if fl&2: os.makedirs(q,exist_ok=True); continue
    os.makedirs(os.path.dirname(q),exist_ok=True)
    left=sz;b=st
    with open(q,'wb') as o:
        while left>0:
            d=rd(b)[:left]; o.write(d); left-=len(d); b+=1
