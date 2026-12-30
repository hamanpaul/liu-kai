"""Independent B2 experiment. CPython 3.11+, isolated mode, standard library only.
No old dictionary, old generated model, prior PoC helpers, exception codes, or
candidate counts. All target characters and frequencies come from Unihan.
"""
import struct, bisect, collections, csv, functools, hashlib, io, itertools, json, os, re, sys, time, zipfile, zlib
from pathlib import Path
from types import ModuleType
import encodings.cp437
D=Path(__file__).resolve().parent
IDS=D.parent/'inputs/ids.txt'
HAN=D.parent/'inputs/Unihan.zip'
FILES={IDS:'bfc70a8c09f9f5616ebf0543bd6681e67314e9f7ae2307e5ae8c6f15bdc5c6a6',
       HAN:'f7a48b2b545acfaa77b2d607ae28747404ce02baefee16396c5d2d7a8ef34b5e'}
SECTIONS=('TRADITIONAL','SIMPLIFIED','TW_SIMPLIFIED','JAPANESE')
def require(condition,message):
    if not condition:raise ValueError(message)
require(sys.flags.isolated and sys.flags.no_site,"python -I -S -X utf8 generate.py <new-folder>")
extensions=sys.argv[2:]==['--han-extensions']
shapes_only=extensions or sys.argv[2:]==['--han']
if extensions:
    # CHISE 705448fa48702f98de8a23bd69349028270c9814. Glyph structures only.
    for block,sha in zip("GHIJ",(
        "1f8f8cc7d911ccf86c196ce4de43d7e4ca03689ee83d4e3e380120eac336c64d",
        "e239d31373777a953c755ba99ae7a502a33823bddd0fc9af4e61e3cd8f209e0c",
        "a84694c801290033b7e3f79303c71fcdcae595afc3a47481496dc051832369d0",
        "0910def2870d1e4cb38c4064f060de5efc48bb73fee6d5f7447657fa121fa260"),strict=True):
        FILES[IDS.parent/f'IDS-UCS-Ext-{block}.txt']=sha
four_keys=sys.argv[2:]==['--hierarchy-visible']
hierarchy_only=four_keys or sys.argv[2:]==['--hierarchy']
require((len(sys.argv)==2 or shapes_only or hierarchy_only) and re.fullmatch('[a-z0-9_-]+',sys.argv[1]),"use a fresh subdirectory")
OUT=D/sys.argv[1]
OUT.mkdir()
# Enforce an input allowlist before any application data is read. This is an
# audit check on this Python program, not an OS sandbox or a legal clean room.
reads=[]
def audit(event,a):
    if event=='open' and not isinstance(a[0],int):
        p=Path(a[0]).absolute()
        if (a[2] & (os.O_WRONLY|os.O_RDWR|os.O_CREAT))!=0:
            require(p.parent==OUT and a[1] and '+' not in a[1],"unexpected output "+str(p))
        else:
            require(p in FILES or p in (D/'generate.py', D/'roots.py') or (four_keys and p==D/'visible.py'),"unexpected read "+str(p))
            reads.append(p.relative_to(D.parent).as_posix())
    if event in ('subprocess.Popen','os.system','socket.connect','os.listdir','os.scandir'):
        raise RuntimeError(event)
sys.addaudithook(audit)
def digest(data):return hashlib.sha256(data).hexdigest()
inputs={p:p.read_bytes() for p in FILES}
for p,b in inputs.items():require(digest(b)==FILES[p],'input digest '+p.name)
meta={'program':digest((D/'generate.py').read_bytes()),'inputs':{p.name:FILES[p] for p in FILES},
      'version':'B2','python':sys.version.split()[0],'sections':{},'files':{}}
def write(name,blob):
    raw=blob if isinstance(blob,bytes) else blob.encode('utf8')
    (OUT/name).write_bytes(raw)
    meta['files'][name]=digest(raw)

source = (D/'roots.py').read_bytes()
meta['roots_sha256'] = digest(source)
inventory = ModuleType("roots")
exec(compile(source, "roots.py", "exec"), inventory.__dict__)
family, ending = inventory.baseline_family, inventory.baseline_ending
digits, pieces = inventory.digits, inventory.pieces

def han(ch):
    cp=ord(ch)
    return 0x3400<=cp<=0x4dbf or 0x4e00<=cp<=0x9fff or 0x20000<=cp<=0x3347f or cp==0x3007

# Restrict imported fields: no Cangjie, Wubi or other input-method data.
wanted={'kBigFive','kCNS1986','kGB0','kJis0','kJoyoKanji','kTGH','kTotalStrokes','kIICore',
        'kTraditionalVariant','kSimplifiedVariant','kHanyuPinlu'}
u=collections.defaultdict(dict)
with zipfile.ZipFile(io.BytesIO(inputs[HAN])) as z:
    for fn in ('OtherMappings','Readings','Variants','IRGSources'):
        for line in z.read('Unihan_'+fn+'.txt').decode('utf8').splitlines():
            if not line.startswith('U+'):continue
            code,k,v=line.split('\t')
            if k in wanted:
                ch=chr(int(code[2:],16))
                if han(ch):u[k][ch]=v
def variants(ch,kind):
    spec=u[kind].get(ch,'')
    return list(dict.fromkeys(chr(int(v,16)) for v in re.findall(r'U\+([A-F0-9]+)',spec))) or [ch]
freq={ch:sum(map(int,re.findall(r'\((\d+)\)',v))) for ch,v in u['kHanyuPinlu'].items()}
def score(ch):
    return max([freq.get(ch,0)]+[freq.get(c,0) for c in variants(ch,'kSimplifiedVariant')])
def rank(ch):
    return (-score(ch),int(u['kTotalStrokes'].get(ch,'999').split()[0]),ord(ch))

ids={}
for line in inputs[IDS].decode('utf8').splitlines():
    if not line.startswith('U+'):continue
    _,ch,*items=line.split('\t')
    opts=[]
    for item in items:
        text,_,reg=item.partition('[')
        if text and text!=ch and '&' not in text:
            opts.append((text,reg.rstrip(']')))
    if opts:ids[ch]=opts
if extensions:
    for path,raw in inputs.items():
        if path in (IDS,HAN):continue
        for line in raw.decode('utf8').splitlines():
            if not line.startswith('U+'):continue
            cp,ch,expr,*_=line.split('\t')
            require(chr(int(cp[2:],16))==ch,'invalid extension scalar')
            # Ignore annotation fields, self-references and external entities.
            if ch not in ids and expr!=ch and '&' not in expr and expr:
                ids[ch]=[(expr,'')]
def shape(ch,region):
    opts=ids.get(ch,())
    for query in [region,'']:
        for s,r in opts:
            if query in r:return s
    return ''
def parse(expr):
    return inventory.parse_shape(expr, compact=False)
@functools.lru_cache(None)
def children(c,region):
    if type(c)==tuple:return c
    form=shape(c,region)
    if form:
        try:
            tree,i=parse(form)
            if len(form)==i:return tree if type(tree)==tuple else (tree,)
        except IndexError:pass
    if c in pieces and pieces[c]!=c:return tuple(pieces[c])
    return ()

def formula(region):
    @functools.lru_cache(None)
    def break_up(t,depth):
        if not depth:return ()
        groups=[]
        if t in family:groups.append((t,))
        ps=children(t,region)
        if ps:
            options=[break_up(p,depth-1) for p in ps]
            for parts in itertools.product(*options):
                groups.append(sum(parts,()))
        # Form-based alternative for an opaque or differently grouped component.
        if type(t)==str and t in pieces and tuple(pieces[t])!=ps and t not in pieces[t]:
            args=[break_up(p,depth-1) for p in pieces[t]]
            if all(args):groups.append(sum((x[0] for x in args),()))
        # Prefer a larger component over several small ones. Stable ties use IDS order.
        return tuple(sorted(dict.fromkeys(groups),key=len)[:3])
    def predict(ch):
        seen=set();answers=[]
        for roots in break_up(ch,8):
            letters=''.join(family[x] for x in roots)
            if len(letters)<3 and ch not in digits:
                stroke=ending.get(ch,ending.get(roots[-1]))
                if not stroke:continue
                letters+=stroke
            if len(letters)>4:letters=letters[:3]+letters[-1]
            if letters not in seen:
                seen.add(letters)
                answers.append((letters,''.join(roots)))
        return answers
    return predict

tw=set(u['kCNS1986'])|set(u['kBigFive'])|digits
cn=set(u['kGB0'])|set(u['kTGH'])|digits
jp=set(u['kJis0'])|set(u['kJoyoKanji'])|digits
regions=['T','G','T','J']

# Recompute the clean B1 control from shapes. Never import an earlier dictionary.
modes=list(zip(SECTIONS,[tw,cn,cn,jp],regions))
scopes={(s,c):variants(c,'kTraditionalVariant') if s=='TW_SIMPLIFIED' else [c]
        for s,scope,r in modes for c in sorted(scope)}
def generate(builder):
    by_mode={}
    for region in ('T','G','J'):
        predict=functools.lru_cache(None)(builder(region))
        for s,scope,r in modes:
            if r!=region:continue
            for c in sorted(scope):
                choices={}
                for form in scopes[s,c]:
                    for k,components in predict(form):
                        choices.setdefault(k,(form,components))
                by_mode[s,c]=dict(list(choices.items())[:3])
        predict.cache_clear()
    return by_mode

# Public features from the B1 layered experiment. Do not train on the reference.
local={'T':{c for c,v in u['kCNS1986'].items() if v.startswith('1-')},
       'G':{c for c,v in u['kTGH'].items() if v.startswith('2013:') and int(v[5:])<=3500},
       'J':set(u['kJoyoKanji'])}
def ordered(proposals,bonus=32):
    index=collections.defaultdict(dict)
    for (s,c),d in proposals.items():
        for v,k in enumerate(d):index[s,k][c]=v
    rows=[]
    for s,scope,r in sorted(modes,key=lambda m:regions.index(m[2])):
        tag='G' if s=='TW_SIMPLIFIED' else r
        for sec,k in sorted(index):
            if sec!=s:continue
            items=index[s,k]
            def weight(c):
                if bonus is None:return (items[c]!=0,*rank(c))
                points=bonus*(items[c]==0)+score(c).bit_length()+3*(c in local[tag])+(tag in u['kIICore'].get(c,'')[1:])
                return (-points,items[c]!=0,*rank(c))
            for pos,c in enumerate(sorted(items,key=weight),1):
                rows.append((s,k,c,str(pos),str(items[c])))
    return rows
def serialize(rows):
    return ('section\tcode\ttext\tposition\tvariant\n'+''.join('\t'.join(row)+'\n' for row in rows)).encode()
if not (shapes_only or hierarchy_only):
    control=generate(formula)
    layered=serialize(ordered(control))
    control_digest=digest(layered)
    require(control_digest=='a15fef04b50ab08dc227ba284025d71f71e0591e0fccbd72122e147869262a7e',
            'B1 layered regeneration '+control_digest)
    meta['control_sha256']=control_digest
    write('layered.tsv',layered)
    for name,bonus,expected in (
        ('plain',None,'347e40de0f2562c3aecea58512ccd548c6685cfbd52392df83cdd19e3d87b2f3'),
        ('blended',4,'89cc3c39114007017c4244ec6d8e5c9b4ec3ce5e8d2b51116d0c3357366e65e7')):
        payload=serialize(ordered(control,bonus))
        require(digest(payload)==expected,'B1 ranking '+name)
        write(name+'.tsv',payload)

family, ending = inventory.family, inventory.ending
UNKNOWN = inventory.UNKNOWN
structural=[]
if four_keys:
    visible={}
    exec(compile((D/'visible.py').read_bytes(),'visible.py','exec'),visible)
    streams=[]
def refined(region):
    splits, derive = inventory.reader(ids, region)

    if hierarchy_only:
        if four_keys:
            read=visible['reader'](family,splits)
        def hierarchy(ch):
            choices=derive(ch,10)
            if four_keys:
                # Same population and same budget for both controls. Do not
                # force a longer shape onto a numeral or an intact short form.
                before=after=()
                if choices and ch not in digits and len(choices[0][1])>=4:
                    before=tuple(''.join(family.get(p,UNKNOWN) for p in parts)
                                 for _,parts in choices if len(parts)>=4)
                    after=read(ch)
                streams.append(' '.join(before)+'\t'+' '.join(after)+'\n')
            if ch in digits or not choices:return '-'
            primary=choices[0][1]
            if len(primary)<3 or UNKNOWN in primary:return '-'
            # Derive each immediate IDS child at the same depth as in its parent.
            # Compare root identities before converting to keys shared by allographs.
            for children in splits(ch,ids_only=True):
                if len(children)<2:continue
                groups=[derive(child,9) for child in children]
                if not all(groups):continue
                parts=[group[0][1] for group in groups]
                if ''.join(parts)!=primary:continue
                last=ending.get(ch,ending.get(primary[-1],UNKNOWN))
                return ' '.join([last]+[''.join(family[p] for p in part) for part in parts])
            return '-'
        return hierarchy

    # Export shapes, never reference codes, for the native component experiment.
    # Each reusable root gets at most one alternative decomposition per region.
    for token,letter in sorted(family.items()):
        alternatives=derive(token,10)
        split=next((p for _,p in alternatives if len(p)>1 and UNKNOWN not in p and token not in p),'')
        structural.append(('R',region,token,letter,ending.get(token,'?'),split or '-'))
    def predict(ch):
        out={}
        choices=derive(ch,10)
        if choices:
            structural.append(('G',region,ch,str(int(ch in digits)),ending.get(ch,'?'),choices[0][1]))
        if shapes_only:return
        for cost,parts in choices:
            if out and cost>choices[0][0]+1:continue  # no speculative splits of a known root
            if ch in digits and out:break
            used=parts if len(parts)<=4 else parts[:3]+parts[-1]
            # An unresolved group can be ignored only when strictly inside the
            # skipped portion and the first three and last roots are all known.
            if UNKNOWN in used:continue
            letters=''.join(family[x] for x in used)
            if len(letters)<3 and ch not in digits:
                tail=ending.get(ch,ending.get(parts[-1]))
                if not tail:continue
                letters+=tail
            out.setdefault(letters,parts)
        return out.items()
    return predict

if hierarchy_only:
    # Same form and row order as scope.tsv, generated solely from the public inputs.
    predictors={region:refined(region) for region in dict.fromkeys(regions)}
    write('hierarchy.txt',''.join(predictors[r](scopes[s,c][0])+'\n'
                                  for s,scope,r in modes for c in sorted(scope)))
    if four_keys:
        write('visible.tsv',''.join(streams))
    sys.exit(0)
if shapes_only:
    # A sorted stream of Unicode scalars only. Native compose owns all coding.
    predict=refined('T')
    for ch in sys.stdin.buffer.read().decode('utf8'):predict(ch)
else:
    new=generate(refined)
write('shapes.tsv',''.join('\t'.join(row)+'\n' for row in structural))
if shapes_only:sys.exit(0)
write('scope.tsv',''.join('\t'.join((s,c,r,scopes[s,c][0],str(score(c))))+'\n'
                        for s,scope,r in modes for c in sorted(scope)))
for ch,parts in [('天','干乀'),('機','木幺幺丶𭠍人'),('靈','雨口口口巫'),('學','𦥑㐅乂冖子')]:
    require(next(iter(new['TRADITIONAL',ch].values()))[1]==parts,'shape test '+ch)
merged={}
explanations=['section\ttext\tshape\tcode\tvariant\tcomponents\torigin\tfrequency']
unresolved=['section\ttext\tforms']
for (s,ch),b in new.items():
    a=control[s,ch]
    # Keep the old independent primary derivation as insurance within the same
    # three-code budget. No reference data or index popularity enters this step.
    keys=list(dict.fromkeys([*list(b)[:1],*list(a)[:1],*b,*a]))[:3]
    pick={}
    for i,k in enumerate(keys):
        source=b if k in b else a
        form,roots=source[k]
        pick[k]=(form,roots)
        explanations.append('\t'.join((s,ch,form,k,str(i),roots,'B2' if k in b else 'B1',str(score(ch)))))
    merged[s,ch]=pick
    if not pick:unresolved.append('\t'.join((s,ch,''.join(scopes[s,ch]))))
    require(len(pick)<=3 and all(1<=len(k)<=4 and k.isascii() and k.isalpha() for k in pick),'bad key')
rows=ordered(merged)
write('dictionary.tsv',serialize(rows))
write('decompositions.tsv','\n'.join(explanations)+'\n')
write('unresolved.tsv','\n'.join(unresolved)+'\n')
# A2 wide index with 16-bit source order + 6-bit inverse position. Mark the
# changed bit layout as kind 8 so a kind-7 reader cannot silently misread it.
alphabet="',.[]abcdefghijklmnopqrstuvwxyz"
img=bytearray(128)
img[:8]=b'LKPOC002';img[8:39]=alphabet.encode();img[39]=8
def u16(a):return struct.pack('<%dH'%len(a),*a)
for no,(s,scope,r) in enumerate(modes):
    subset=[item for item in rows if item[0]==s]
    peak=max(int(row[3]) for row in subset)
    n=len(subset)
    meta['sections'][s]=dict(scope=len(scope),pairs=n,keys=len(set(x[1] for x in subset)),
        encoded=sum(bool(merged[s,c]) for c in scope),raw=sum(bool(new[s,c]) for c in scope),
        recovered=sum(bool(new[s,c]) and not control[s,c] for c in scope),
        primary_changed=sum(bool(control[s,c]) and next(iter(control[s,c]))!=next(iter(merged[s,c])) for c in scope),
        peak=peak)
    require(n<65536 and peak<=64,str(meta['sections'][s]))
    entries=[]
    for order,(_,code,c,p,_) in enumerate(subset):
        bits=sum((alphabet.index(k)+1)<<(15-5*j) for j,k in enumerate(code))
        entries.append((bits,ord(c),64-int(p),order,len(code)))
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
write('wide.bin',bytes(img))
meta['primitives']=len(family)
meta['read_files']=sorted(set(reads))
data=json.dumps(meta,ensure_ascii=False,indent=2,sort_keys=True).encode('utf8')
(OUT/'freeze.json').write_bytes(data)
print('B2',digest(data),'bytes',len(img))
print(meta['sections'])
