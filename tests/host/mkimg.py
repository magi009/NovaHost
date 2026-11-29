import struct, sys, random
img = bytearray(open(sys.argv[1],'rb').read())
BPS=512; SPC=2; RES=4; NF=2; FSZ=6; ROOTENT=512
ROOT=RES+NF*FSZ; DATA=ROOT+ROOTENT*32//512; CB=SPC*BPS
def fat_get(c):
    o=RES*BPS + c + c//2; v=img[o]|img[o+1]<<8
    return (v>>4) if c&1 else v&0xFFF
def fat_set(c,val):
    for f in range(NF):
        o=(RES+f*FSZ)*BPS + c + c//2; v=img[o]|img[o+1]<<8
        if c&1: v=(v&0x000F)|(val<<4)
        else: v=(v&0xF000)|val
        img[o]=v&0xFF; img[o+1]=v>>8
free=[c for c in range(3,2026) if fat_get(c)==0]
random.seed(1)
def alloc(n, frag=False):
    global free
    if frag:
        pick=sorted(random.sample(free[:400], n))
    else: pick=free[:n]
    for c in pick: free.remove(c)
    for a,b in zip(pick,pick[1:]): fat_set(a,b)
    fat_set(pick[-1],0xFFF); return pick
def coff(c): return (DATA+(c-2)*SPC)*BPS
def write_data(chain,data):
    for i,c in enumerate(chain):
        chunk=data[i*CB:(i+1)*CB]; img[coff(c):coff(c)+len(chunk)]=chunk
def sfn_sum(n):
    s=0
    for b in n: s=(((s&1)<<7)+(s>>1)+b)&0xFF
    return s
def entries(longname, short, attr, cl, size, nt=0, lfn=True):
    out=[]
    if lfn:
        u=longname.encode('utf-16-le'); units=[u[i:i+2] for i in range(0,len(u),2)]
        units.append(b'\0\0')
        while len(units)%13: units.append(b'\xff\xff')
        n=len(units)//13; cs=sfn_sum(short)
        for seq in range(n,0,-1):
            e=bytearray(32); e[0]=seq|(0x40 if seq==n else 0); e[11]=0x0F; e[13]=cs
            pos=[1,3,5,7,9,14,16,18,20,22,24,28,30]
            for i,p in enumerate(pos): e[p:p+2]=units[(seq-1)*13+i]
            out.append(bytes(e))
    e=bytearray(32); e[0:11]=short; e[11]=attr; e[12]=nt
    struct.pack_into('<HH',e,22,(14<<11)|(30<<5),((2026-1980)<<9)|(11<<5)|29)
    struct.pack_into('<HI',e,26,cl,size); out.append(bytes(e)); return out
def dir_append(dir_chain, ents):
    # find first free slot sequence in dir clusters
    slots=[]
    for c in dir_chain:
        for i in range(CB//32): slots.append(coff(c)+i*32)
    k=0
    while img[slots[k]]!=0: k+=1
    for e in ents: img[slots[k]:slots[k]+32]=e; k+=1
files={}
def add_file(dirchain, name, short, data, nt=0, lfn=True, frag=False):
    n=max(1,(len(data)+CB-1)//CB) if data else 0
    chain=alloc(n,frag) if n else [0]
    if n: write_data(chain,data)
    dir_append(dirchain, entries(name, short, 0x20, chain[0], len(data), nt, lfn))
    files[name]=data
k=[2]
add_file(k,'Lullaby demo payload.bin',b'LULLAB~1BIN', bytes(random.getrandbits(8) for _ in range(150000)), frag=True)
add_file(k,'README.TXT',b'README  TXT', b'hola mundo\r\n', lfn=False)
add_file(k,'seedsow.nro',b'SEEDSOW NRO', bytes(range(256))*10, nt=0x18, lfn=False)
# deleted entry
dir_append(k,[b'\xe5'+b'ELETED TXT'+b'\x20'+bytes(20)])
add_file(k,'Ñandú – ünicode 🎵.txt',b'NANDU-~1TXT', 'contenido ñ'.encode()*5)
add_file(k,'vacio.dat',b'VACIO   DAT', b'', nt=0x18, lfn=False)
sub=alloc(8,True)
for c in sub: img[coff(c):coff(c)+CB]=bytes(CB)
dir_append(k, entries('sub folder', b'SUBFOL~1   ', 0x10, sub[0], 0))
# long dir needing 2 clusters: many files in sub
for i in range(40):
    add_file(sub, f'archivo numero {i:02d} con nombre largo.bin', f'ARCHIV~{i%10}BIN'.encode()[:11].ljust(11,b' '), bytes([i])*(i*100))
big=bytes(random.getrandbits(8) for _ in range(376*1024-150000-5000))
add_file(k,'kaiHEN_big.bin',b'KAIHEN~1BIN',big, frag=True)
open(sys.argv[2],'wb').write(img)
def jsum(d):
    s=0
    for b in d: s=(s*31+b)&0xFFFFFFFF
    return s
for n,d in files.items():
    if not n.startswith('archivo'): print(f"{n!r} size={len(d)} sum={jsum(d):08x}")
