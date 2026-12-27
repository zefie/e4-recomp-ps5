import sys,struct,re,bisect
img=open(sys.argv[1],'rb').read(); B=0x82000000; W=struct.unpack('>%dI'%(len(img)//4),img)
F=sorted(int(a,16) for a in re.findall(r'\{ 0x([0-9A-F]{8}), \w+ \}',open(sys.argv[2]).read()))
own=lambda a:F[bisect.bisect_right(F,a)-1]
T=[int(x,16) for x in sys.argv[3:]]
for i,v in enumerate(W):
    a=B+4*i
    if v in T: print(hex(v),'ptr at',hex(a))
    if v>>26==18 and not v&2 and 0x82250000<=a<=F[-1]:
        t=(a+(((v&0x3fffffc)^0x2000000)-0x2000000))&0xffffffff
        if t in T: print(hex(t),'called at',hex(a),'in sub_%08X'%own(a))
