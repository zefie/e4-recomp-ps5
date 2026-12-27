import sys,struct
d=open(sys.argv[1],'rb').read(); u=lambda o:struct.unpack_from('>I',d,o)[0]
print(d[:4],'hdr',hex(u(4)),'data',hex(u(8)),'n',u(12))
for i in range(u(12)):
    o=16+i*16; t=d[o:o+4].decode('latin1'); off,sz,nm=u(o+4),u(o+8),u(o+12); e=d.index(b'\0',12+nm); name=d[12+nm:e].decode('latin1'); x=''
    if t=='TX2D':
        f=[u(12+off+28+k*4) for k in range(6)]; w=(f[2]&0x1fff)+1; h=((f[2]>>13)&0x1fff)+1
        x=f'{w}x{h} fmt {f[1]&63} endian {(f[1]>>6)&3} tiled {f[0]>>31} pitch {((f[0]>>22)&0x1ff)*32} base {f[1]&0xfffff000:#x}'
    print(i,t,name,x)
