import sys,struct,zlib
d=open(sys.argv[1],'rb').read(); want=set(sys.argv[3:]); u=lambda o:struct.unpack_from('>I',d,o)[0]
data=12+u(4)
def toff(x,y,w,lb=2):
    aw=(w+31)&~31
    macro=((x>>5)+(y>>5)*(aw>>5))<<(lb+7)
    micro=((x&7)+((y&6)<<2))<<lb
    o=macro+((micro&~15)<<1)+(micro&15)+((y&8)<<(3+lb))+((y&1)<<4)
    return ((o&~511)<<3)+((o&448)<<2)+(o&63)+((y&16)<<7)+((((((y&8)>>2)+(x>>3))&3))<<6)
for i in range(u(12)):
    o=16+i*16; off,nm=u(o+4),u(o+12); name=d[12+nm:d.index(b'\0',12+nm)].decode()
    if name not in want: continue
    f=[u(12+off+28+k*4) for k in range(6)]; w=(f[2]&0x1fff)+1; h=((f[2]>>13)&0x1fff)+1; pitch=((f[0]>>22)&0x1ff)*32; b=data+(f[1]&0xfffff000)
    raw=bytearray()
    for y in range(h):
        raw.append(0)
        for x in range(w):
            a,r,g,bl=d[b+toff(x,y,pitch):b+toff(x,y,pitch)+4]; raw+=bytes((r,g,bl))
    ck=lambda t,c:struct.pack('>I',len(c))+t+c+struct.pack('>I',zlib.crc32(t+c))
    open(f'{sys.argv[2]}/{name}.png','wb').write(b'\x89PNG\r\n\x1a\n'+ck(b'IHDR',struct.pack('>IIBBBBB',w,h,8,2,0,0,0))+ck(b'IDAT',zlib.compress(bytes(raw)))+ck(b'IEND',b'')); print(name,w,h)
