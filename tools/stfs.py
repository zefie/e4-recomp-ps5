import sys,struct
f=open(sys.argv[1],'rb'); h=f.read(0xB000)
be=lambda o,n:int.from_bytes(h[o:o+n],'big')
print('magic',h[:4],'hdrsize',hex(be(0x340,4)),'content',hex(be(0x344,4)),'metaver',be(0x348,4))
print('mediaid',hex(be(0x354,4)),'ver',hex(be(0x358,4)),'title',hex(be(0x360,4)),'exectype',h[0x367])
print('licenses',[(h[0x22c+i*16:0x234+i*16].hex(),be(0x234+i*16,4),be(0x238+i*16,4)) for i in range(16) if any(h[0x22c+i*16:0x23c+i*16])])
print('name',h[0x411:0x491].decode('utf-16-be').split('\0')[0],'| title',h[0x1691:0x1711].decode('utf-16-be').split('\0')[0])
vd=h[0x379:0x39d]; print('voldesc',vd.hex(),'voltype',be(0x3a9,4))
sep=vd[2]; cnt=int.from_bytes(vd[3:5],'little'); tb=int.from_bytes(vd[5:8],'little'); alloc=int.from_bytes(vd[28:32],'big')
print('sep',sep,'ftcount',cnt,'ftblock',tb,'alloc',alloc)
base=(be(0x340,4)+0xfff)&~0xfff
shift=0 if sep&1 else 1
def off(b):
    r=b+((b//0xaa+1)<<shift)
    if b>=0xaa: r+=(b//0x70e4+1)<<shift
    if b>=0x70e4: r+=1<<shift
    return base+r*0x1000
def nxt(b):
    # level0 hash table sits just before its group of 0xaa blocks
    g=b//0xaa*0xaa
    for k in range(1<<shift):
        pass
    f.seek(off(g)-(0x1000<<shift)+ (b%0xaa)*0x18); e=f.read(0x18); return e[0x14],int.from_bytes(e[0x15:0x18],'big')
if h[:4] in (b'LIVE',b'PIRS',b'CON '):
    b=tb; ents=[]
    for _ in range(cnt):
        f.seek(off(b)); d=f.read(0x1000)
        for i in range(64):
            e=d[i*64:i*64+64]; n=e[0x28]&0x3f
            if n: ents.append((e[:n].decode('latin1'),e[0x28]>>6,int.from_bytes(e[0x2f:0x32],'little'),int.from_bytes(e[0x32:0x34],'big'),int.from_bytes(e[0x34:0x38],'big')))
        b=nxt(b)[1]
    for i,(n,fl,st,par,sz) in enumerate(ents): print(i,n,'DIR' if fl&2 else '', 'contig' if fl&1 else '',st,'parent',par if par!=0xffff else '/',sz)
