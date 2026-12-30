"""B3 independent extension. Run under CPython 3.11 -B -I -S -X utf8."""
import bisect,collections,encodings.cp437,hashlib,io,json,os,re,struct,sys,zipfile,zlib
from pathlib import Path
here=Path(__file__).resolve().parent
base=here.parent
files={
    'b2/first/dictionary.tsv':'dda508a33009160a8ab3d8fc2f934456c4b386fb64ff57aa88cee7b87a04b81d',
    'b2/first/decompositions.tsv':'abd1fc5059ec533a202a70238dd55d17bbd1d74e8d535ff69f64703318dd2e49',
    'inputs/Unihan.zip':'f7a48b2b545acfaa77b2d607ae28747404ce02baefee16396c5d2d7a8ef34b5e',
    'inputs/ids.txt':'bfc70a8c09f9f5616ebf0543bd6681e67314e9f7ae2307e5ae8c6f15bdc5c6a6',
    'inputs/graphics-bddc96d.txt':'a28c478b5178e98f67f510b2d52fde08a69dc664654ef43498253b9b764d46ee',
}
def check(x,msg):
    if not x:raise ValueError(msg)
check(sys.flags.isolated and sys.flags.no_site and sys.dont_write_bytecode and __debug__,'use -B -I -S')
check(len(sys.argv)==2 and re.fullmatch('[a-z0-9_-]+',sys.argv[1]),'fresh output directory')
out=here/sys.argv[1];out.mkdir()
allowed=set(files)|{'b3/generate.py','b3/geometry.py'}
reads=set()
def audit(event,args):
    if event=='open' and not isinstance(args[0],int):
        p=Path(args[0]).absolute()
        if args[2] & (os.O_WRONLY|os.O_RDWR|os.O_CREAT):
            if p.parent!=out or not args[1] or '+' in args[1]:raise PermissionError(p)
        else:
            name=p.relative_to(base).as_posix()
            if name not in allowed:raise PermissionError(name)
            reads.add(name)
    if event in ('subprocess.Popen','os.system','socket.connect','os.listdir','os.scandir'):
        raise PermissionError(event)
sys.addaudithook(audit)
def digest(b):return hashlib.sha256(b).hexdigest()
inputs={k:(base/k).read_bytes() for k in allowed}
for p,h in files.items():check(digest(inputs[p])==h,p)
# Load the small helper from verified local paths inside the same audit boundary.
import types
geo=types.ModuleType('geometry')
exec(compile(inputs['b3/geometry.py'],'geometry.py','exec'),geo.__dict__)
geo.tests()
meta={'version':'B3','inputs':{k:digest(inputs[k]) for k in sorted(allowed)},'files':{},'sections':{}}
def write(name,blob):
    if isinstance(blob,str):blob=blob.encode()
    (out/name).write_bytes(blob)
    meta['files'][name]=digest(blob)
def lines(name):
    for line in inputs[name].decode().splitlines()[1:]:yield line.split('\t')

modes=['TRADITIONAL','SIMPLIFIED','TW_SIMPLIFIED','JAPANESE']
old=collections.defaultdict(list)
bychar=collections.defaultdict(list)
for s,k,c,p,v in lines('b2/first/dictionary.tsv'):
    check(int(p)==1+len(old[s,k]),'rank')
    old[s,k].append((c,int(v)))
    bychar[s,c].append(k)
primitives={}
primary={}
for s,c,f,k,v,r,source,frequency in lines('b2/first/decompositions.tsv'):
    if v=='0':primary[s,c]=(f,k,r,int(frequency))
    # Only recover the B2 shape families. Earlier B1 alternatives may use
    # different geometry and cannot be combined into this mapping.
    if source=='B2':
        used=r if len(r)<=4 else r[:3]+r[-1]
        for token,key in zip(used,k):
            check(primitives.setdefault(token,key)==key,'ambiguous shape')
check(len(primitives)==330 and len(primary)==40074,'B2')
enclosed=set()
for line in inputs['inputs/ids.txt'].decode().splitlines():
    if not line.startswith('U+'):continue
    _,ch,*forms=line.split('\t')
    if any(f.startswith('⿴囗') for f in forms):enclosed.add(ch)
medians={}
for line in inputs['inputs/graphics-bddc96d.txt'].splitlines():
    record=json.loads(line)
    check(set(record)=={'character','strokes','medians'},'graphics only')
    medians[record['character']]=tuple(geo.resample(p) for p in record['medians'])
check(len(medians)==9574,'stroke data')
segmenter=geo.Segmenter(medians,primitives)
for example in '相林材':
    check(segmenter.best(medians[example][:4])[1]=='木','compressed tree radical')
    route=segmenter.split(medians[example])
    check(route is None or route.startswith('木'),'oversplit tree radical')
# Independent regional priority when assigning the new shortcuts.
region=dict(zip(modes,'TGGJ'))
common={'T':set(),'G':set(),'J':set()}
core={}
with zipfile.ZipFile(io.BytesIO(inputs['inputs/Unihan.zip'])) as z:
    for part in ['IRGSources','OtherMappings']:
        for line in z.read('Unihan_'+part+'.txt').decode().splitlines():
            if not line.startswith('U+'):continue
            cp,k,v=line.split('\t')
            ch=chr(int(cp[2:],16))
            if k=='kCNS1986' and v.startswith('1-'):common['T'].add(ch)
            if k=='kTGH' and v.startswith('2013:') and int(v[5:])<=3500:common['G'].add(ch)
            if k=='kJoyoKanji':common['J'].add(ch)
            if k=='kIICore':core[ch]=v[1:]
def priority(s,c):
    f,k,r,freq=primary[s,c];tag=region[s]
    return (-(freq.bit_length()+3*(c in common[tag])+(tag in core.get(c,''))),-freq,ord(c))

# All proposals are computed before collision handling. None can reorder B2.
pool=collections.defaultdict(dict)
analysis={}
for f in sorted({p[0] for p in primary.values()}):
    if f not in medians:continue
    paths=medians[f]
    analysis[f]=(geo.tail(paths),segmenter.split(paths,f in enclosed))
counts=collections.Counter()
short=collections.defaultdict(list)
def propose(s,c,k,which,path):
    if not k or k in bychar[s,c]:return
    check(1<=len(k)<=4 and k.isascii() and k.isalpha(),'invalid code')
    pool[s,k].setdefault(c,(which,path))

for (s,c),(f,k,r,freq) in sorted(primary.items()):
    if f in analysis:
        counts['shapes']+=1
        tail,order=analysis[f]
        if tail and len(r)<3 and len(k)==len(r)+1:
            counts['tail_seen']+=1
            if tail==k[-1]:counts['tail_same']+=1
            propose(s,c,k[:-1]+tail,'geometry',r)
        if order and len(r)>1 and (len(order)>=3 or tail):
            code=''.join(primitives[x] for x in order)
            if len(code)<3:code+=tail
            if len(code)>4:code=code[:3]+code[-1]
            counts['splits']+=1
            if code==k:counts['split_same']+=1
            propose(s,c,code,'order',order)
    if freq==0 or len(k)<2:continue
    # One free single-letter slot or one two-letter abbreviation per character.
    # Dropping a supplemental final stroke is preferred to arbitrary omissions.
    short[s,k[:1]].append((priority(s,c),0,c,'initial'))
    if len(k)>=3:
        short[s,k[:2]].append((priority(s,c),0 if len(r)==2 else 2,c,'omit-tail' if len(r)==2 else 'prefix'))
        short[s,k[0]+k[-1]].append((priority(s,c),1,c,'outer'))

assist='vrsfwlcb'
def reserved(s,k,index):
    return (len(k)>1 and k[-1] in assist and len(index.get((s,k[:-1]),()))>1+assist.index(k[-1]))
claimed=set()
for s,k in sorted(short,key=lambda t:(len(t[1]),t)):
    if (s,k) in old or (s,k) in pool or reserved(s,k,old):continue
    options=sorted(short[s,k],key=lambda x:(x[0][0],x[1],x[0][1:]))
    for rank,rule,c,why in options:
        if (s,c) in claimed:continue
        propose(s,c,k,'short',why)
        claimed.add((s,c))
        break

now={k:list(v) for k,v in old.items()}
log=['section\tcode\ttext\trule\tbasis']
# A new exact code must not consume a live assisted choice. Shorter codes
# are resolved first. Preserve every old position, even for a dense key.
for s,k in sorted(pool,key=lambda t:(len(t[1]),t)):
    if (s,k) not in now and reserved(s,k,now):
        counts['reserved']+=len(pool[s,k]);continue
    for c in sorted(pool[s,k],key=lambda c:priority(s,c)):
        origin,why=pool[s,k][c]
        group=now.setdefault((s,k),[])
        if len(group)>=64 or len(bychar[s,c])>=6:counts['capacity']+=1;continue
        group.append((c,len(bychar[s,c])))
        bychar[s,c].append(k)
        log.append('\t'.join((s,k,c,origin,why)))
        counts[origin]+=1
for (s,k),seq in old.items():
    check(now[s,k][:len(seq)]==seq,'prefix regression')
    for i,letter in enumerate(assist,1):
        if len(seq)>i and (s,k+letter) not in old:
            check((s,k+letter) not in now,'assist regression')
write('changes.tsv','\n'.join(log)+'\n')
meta['observed']=dict(counts)
alphabet="',.[]abcdefghijklmnopqrstuvwxyz"
img=bytearray(128)
img[:8]=b'LKPOC002';img[8:39]=alphabet.encode();img[39]=8
def u16(v):return struct.pack('<%dH'%len(v),*v)
tsv=['section\tcode\ttext\tposition\tvariant']
for no,s in enumerate(modes):
    entries=[]
    keys=sorted(k for sec,k in now if sec==s)
    for k in keys:
        bits=sum((alphabet.index(x)+1)<<(15-5*j) for j,x in enumerate(k))
        for pos,(c,v) in enumerate(now[s,k],1):
            tsv.append('\t'.join((s,k,c,str(pos),str(v))))
            entries.append((bits,ord(c),64-pos,len(entries),len(k)))
    n=len(entries)
    check(n<65536,'row capacity')
    meta['sections'][s]={'pairs':n,'keys':len(keys),'peak':max(len(now[s,k]) for k in keys)}
    entries.sort(key=lambda x:x[0])
    off=len(img)
    for k,cp,f,i,l in entries:img+=struct.pack('<II',((k&1023)<<22)|(i<<6)|f,cp)
    rev=len(img)
    img+=u16(sorted(range(n),key=lambda i:(entries[i][1],entries[i][4],entries[i][0],entries[i][3])))
    aux=len(img)
    ks=[e[0] for e in entries]
    img+=u16([bisect.bisect_left(ks,k<<10) for k in range(1025)])
    img+=u16([k>>10 for k in ks[::32]]+[ks[-1]>>10])
    struct.pack_into('<IIII',img,40+no*16,n,off,rev,aux)
struct.pack_into('<I',img,124,zlib.crc32(img[128:]))
write('wide.bin',img)
write('dictionary.tsv','\n'.join(tsv)+'\n')
meta['reads']=sorted(reads)
data=(json.dumps(meta,sort_keys=True,indent=2)+'\n').encode()
(out/'freeze.json').write_bytes(data)
print(digest(data),counts,len(img),meta['sections'])
