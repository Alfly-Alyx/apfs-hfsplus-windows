# dmg.py IN OUT GRAINE NOMBRE : abime les arbres, la carte et l'en-tete
import sys,random,struct
d=bytearray(open(sys.argv[1],'rb').read()); random.seed(int(sys.argv[3])); n=int(sys.argv[4])
B=lambda o:struct.unpack_from('>I',d,o)[0]; H=lambda o:struct.unpack_from('>H',d,o)[0]
runs=[]
if H(1024)==0x4244:
    bs=B(1024+0x14); base=H(1024+0x1c)*512
    for o in (0x86,0x96):
        for i in range(3):
            s,c=H(1024+o+4*i),H(1024+o+4*i+2)
            if c: runs.append((base+s*bs,c*bs))
    ns=512; runs.append((H(1024+0x0e)*512,(H(1024+0x12)+7)//8))
else:
    bs=B(1024+40)
    for o in (112,192,272,352):
        for i in range(8):
            s,c=B(1024+o+16+8*i),B(1024+o+20+8*i)
            if c: runs.append((s*bs,c*bs))
    ns=4096
for k in range(n):
    s,l=random.choice(runs)
    used=[x for x in range(s,s+l,512) if any(d[x:x+512])] or [s]
    x=random.choice(used); t=random.randrange(5)
    if t==0: d[x:x+512]=bytes(512)
    elif t==1: d[x+random.randrange(512)]=random.randrange(256)
    elif t==2: d[x+random.randrange(512)]^=1<<random.randrange(8)
    elif t==3: d[x:x+512]=bytes(random.randrange(256) for _ in range(512))
    else: d[x+random.randrange(480):x+490]; o=x+random.randrange(480); d[o:o+16]=bytes(random.randrange(256) for _ in range(16))
open(sys.argv[2],'wb').write(d)
