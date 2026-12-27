import sys
d=open(sys.argv[1],'rb').read()[16:]
def toff(x,y,w,lb):
    macro=((x>>5)+(y>>5)*(w>>5))<<(lb+7); micro=((x&7)+((y&6)<<2))<<lb
    o=macro+((micro&~15)<<1)+(micro&15)+((y&8)<<(3+lb))+((y&1)<<4)
    return ((o&~511)<<3)+((o&448)<<2)+(o&63)+((y&16)<<7)+((((((y&8)>>2)+(x>>3))&3))<<6)
n=192; T=[toff(x,y,n,0) for y in range(n) for x in range(n)]; start=60*512*512+135*384*384*2
rows=[(0,(8,16,24,32,40)),(13,(8,16,24,32,40)),(30,(8,16,24,32,40))]
out=bytearray(n*5*n*len(rows))
for r,(s,fr) in enumerate(rows):
    for c,f in enumerate(fr):
        o=start+(s*45+f)*n*n
        for i,t in enumerate(T): out[(r*n+i//n)*n*5+c*n+i%n]=d[o+t]
open(sys.argv[2],'wb').write(b'P5\n%d %d\n255\n'%(n*5,n*len(rows))+out)
