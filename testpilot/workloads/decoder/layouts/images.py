"""Historical layout controls only. Never import these readers into a generator."""
import bisect
import csv
import hashlib
import io
import itertools
import struct
import sys
import zipfile
import zlib
from pathlib import Path

ALPH = "',.[]abcdefghijklmnopqrstuvwxyz"
SECTIONS = ("TRADITIONAL","SIMPLIFIED","TW_SIMPLIFIED","JAPANESE")
VARIANTS = ("sorted","prefix","tight","mph","trie","hint")
def check(ok, reason):
    if not ok: raise ValueError(reason)
def read_tsv(path):
    groups={s:[] for s in SECTIONS}
    with path.open(encoding="utf8") as f:
        reader=csv.reader(f,delimiter="\t",quoting=csv.QUOTE_NONE)
        check(next(reader)==["section","code","text","freq","order"],"TSV schema")
        for s,c,t,f,o in reader:
            check(len(t)==1 and 0<ord(t)<=65535 and 0<int(f)<128 and int(o)==len(groups[s])<32768,"field overflow")
            groups[s].append((c,t,int(f),int(o)))
    return groups

def verify_apk(path,groups):
    check(hashlib.sha256(path.read_bytes()).hexdigest()=="34f18c1cdf626bd3478ccb53b27bef52c7122ddb02d4ccd66166147b6f9812c4","APK digest")
    with zipfile.ZipFile(path) as z: raw=z.read("assets/bundled.liutable")
    check(hashlib.sha256(raw).hexdigest()=="eb6cd2c28724a992a7864e33e6bf6b123a87f2aa3281a80053287d856786db28","Android dictionary")
    f=io.BytesIO(raw)
    def num(n=4): return int.from_bytes(f.read(n),"big")
    def string(): return f.read(num(2)).decode("utf8")
    check(f.read(8)==b"LIUKAITB" and num()==1,"bundle")
    for _ in range(num()): string();string()
    seen=set()
    for _ in range(num()):
        s=string();string();num()
        rows=[(string(),string(),num(8),i) for i in range(num())]
        check(s not in seen and groups[s]==rows,"APK vs TSV: "+s);seen.add(s)
    check(seen==set(groups) and not f.read(),"APK end")

def pack(c):
    check(1<=len(c)<=4,"key length")
    return sum((ALPH.index(ch)+1)<<(15-5*i) for i,ch in enumerate(c))
def u16(values):return struct.pack("<%dH"%len(values),*values)
def mix(x):
    x=(x^(x>>16))*0x7feb352d & 0xffffffff
    x=(x^(x>>15))*0x846ca68b & 0xffffffff
    return x^(x>>16)

def perfect(keys,starts):
    # Displace multi-key buckets largest first, then place singletons directly.
    # Exactly one output slot per distinct key. Compare the actual key on lookup.
    m=len(keys);nb=(m+2)//3
    for base in range(16):
        buckets=[[] for _ in range(nb)]
        for i,k in enumerate(keys): buckets[mix(k^base)%nb].append(i)
        desc=[0]*nb; slots=[-1]*m; single=[]
        for j in sorted(range(nb),key=lambda x:-len(buckets[x])):
            bucket=buckets[j]
            if not bucket:continue
            if len(bucket)==1:single.append(j);continue
            for seed in range(1,32768):
                salt=seed*0x9e3779b9 & 0xffffffff
                to=[mix(keys[i]^salt)%m for i in bucket]
                if len(set(to))==len(to) and all(slots[t]<0 for t in to):
                    desc[j]=seed
                    for t,i in zip(to,bucket):slots[t]=starts[i]
                    break
            else:break
        else:
            free=[i for i,n in enumerate(slots) if n<0]
            check(len(free)==len(single),"imperfect hash")
            for j,t in zip(single,free):
                desc[j]=32768|t;slots[t]=starts[buckets[j][0]]
            check(sorted(slots)==starts,"not a bijection")
            return struct.pack("<HHI",nb,m,base)+u16(desc)+u16(slots)
    raise RuntimeError("no displacement found")

def trie(keys,starts):
    # Fixed 4 x 5-bit alphabet, zero padded. Breadth-first packed automaton.
    # Each state is (outgoing label mask, base index in next layer).
    out=bytearray(20)
    for level in range(4):
        struct.pack_into("<I",out,4*level,len(out))
        first=0
        for _,g in itertools.groupby(keys,lambda k:k>>(20-level*5)):
            edges={(k>>(15-level*5))&31 for k in g}
            out+=struct.pack("<IH",sum(1<<v for v in edges),first)
            first+=len(edges)
    check(first==len(keys),"automaton leaves")
    struct.pack_into("<I",out,16,len(out))
    return out+u16(starts)

def emit(groups,variant):
    out=bytearray(128);out[:8]=b"LKPOC002";out[8:39]=ALPH.encode();out[39]=VARIANTS.index(variant)
    for no,s in enumerate(SECTIONS):
        rows=sorted(((pack(c),ord(t),f,o,len(c)) for c,t,f,o in groups[s]),key=lambda r:r[0])
        keys=[];starts=[];row_offset=len(out)
        for i,(k,ch,f,o,l) in enumerate(rows):
            if not keys or keys[-1]!=k:keys.append(k);starts.append(i)
            if variant in ("tight","hint"):
                # 10-bit suffix, 7-bit frequency, 15-bit source order, 16-bit text.
                out+=struct.pack("<IH",((k&1023)<<22)|(o<<7)|f,ch)
            else:out+=struct.pack("<IHH",k<<8|f,ch,o)
        rev=len(out)
        out+=u16(sorted(range(len(rows)),key=lambda i:(rows[i][1],rows[i][4],rows[i][0],rows[i][3])))
        aux=len(out)
        if variant in ("prefix","tight","hint"):
            full=[r[0] for r in rows]
            out+=u16([bisect.bisect_left(full,k<<10) for k in range(1025)])
            if variant=="hint":
                # One 16-bit prefix per 32 rows, plus a final upper bound.
                out+=u16([k>>10 for k in full[::32]]+[full[-1]>>10])
        elif variant=="mph":out+=perfect(keys,starts)
        elif variant=="trie":out+=trie(keys,starts)
        struct.pack_into("<IIII",out,40+no*16,len(rows),row_offset,rev,aux)
    struct.pack_into("<I",out,124,zlib.crc32(out[128:]))
    Path(variant+".bin").write_bytes(out)
    return len(out)

if __name__ == "__main__":
    groups = read_tsv(Path("control.tsv"))
    if len(sys.argv) == 2:
        verify_apk(Path(sys.argv[1]), groups)
    else:
        for layout in VARIANTS:
            emit(groups, layout)
            buf = Path(layout + ".bin").read_bytes()
            check(zlib.crc32(buf[128:]) == struct.unpack_from("<I", buf, 124)[0], "CRC")
