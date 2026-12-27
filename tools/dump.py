import subprocess,sys,time
out=sys.argv[1]; p=subprocess.Popen(sys.argv[2:],stdout=open(out+'.log','wb'),stderr=subprocess.STDOUT)
try:
    err=None
    for i in range(60):
        time.sleep(0.25)
        if p.poll() is not None: print('exited',p.returncode); break
        try:
            with open(f'/proc/{p.pid}/mem','rb',0) as m:
                m.seek(0x182250000); t=m.read(64)
                if any(t):
                    time.sleep(0.5); buf=bytearray()
                    for a in range(0,0x800000,0x1000):
                        try: m.seek(0x182000000+a); buf+=m.read(0x1000).ljust(0x1000,b'\0')
                        except OSError: buf+=bytes(0x1000)
                    open(out,'wb').write(buf); print('dumped at',i*0.25,'head',bytes(buf[:16]).hex(),'code',t[:16].hex()); break
                err='code still zero'
        except OSError as e: err=repr(e)
    else: print('gave up',err)
finally: p.kill(); p.wait()
