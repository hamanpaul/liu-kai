"""Independent B2 experiment. CPython 3.11+, isolated mode, standard library only.
No old dictionary, old generated model, prior PoC helpers, exception codes, or
candidate counts. All target characters and frequencies come from Unihan.
"""
import struct, bisect, collections, csv, functools, hashlib, io, itertools, json, os, re, sys, time, zipfile, zlib
from pathlib import Path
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
            require(p in FILES or p==D/'generate.py' or (four_keys and p==D/'visible.py'),"unexpected read "+str(p))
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

# Primitive shape families, grouped by an individual key, NOT full codes.
# Inexact allographs and visual analogies here are hypotheses, not learned.
families={
'a':'金釒钅寸丶也',
'b':'人亽入八丷冫阝阜半比不丬⺀',
'c':'車车七夕虫尸西覀巴中央史',
'd':'日曰刀力大斗鬥歹豆勿',
'e':'一㇀山彐彑尹丑爫爪屮酉与',
'f':'四火灬皿罒网方匚匸戶户戸亡上下',
'g':'女千干甘瓜夾夹臼乇',
'h':'心忄⺗手龵禾龶乎',
'i':'丨亅工言訁讠我欠',
'j':'十扌才井廾卅卆久丩',
'k':'九王⺩斤長长开气丂𠄎尺',
'l':'六立厂广亠乚𠃊𠄌來来未丆𠂆',
'm':'門门米目毛冊册冃',
'n':'冂冖勹宀巾𠂊乀乁㇏',
'o':'〇口囗',
'p':'丿亻彳攵夂夊皮平片卩㔾',
'q':'田弓甲由禺冎𧰨',
'r':'二儿几乃耳刂〢艹艸廿卝艹䒑𠘧',
's':'小少⺌糸糹纟巛川三牛牜⺧生世身',
't':'木朩丁丅于云龴',
'u':'月⺼又雨厶龹凵',
'v':'隹佳衤弗𠂉',
'w':'文水氵氺五辶辵廴瓦午了',
'x':'乂㐅𠂇食飠饣氏牙升',
'y':'土士乛𠃌㇆刁',
'z':'竹⺮子孑止龰足虍舟乍乙卜⺊疋𠃍'}
# A few shapes depend on position, e.g. the two strokes of an independent
# knife vs. a vertical knife. Resolve ambiguous entries explicitly.
family={c:k for k,b in families.items() for c in b}
family.update({'一':'e','丷':'b','刂':'r','𠂉':'v','彡':'m','匕':'f','巳':'l','己':'l',
               '已':'l','儿':'r','非':'r','及':'p','丗':'s','爿':'g','㇉':'k','弋':'a',
               '鳥':'n','马':'m','鱼':'u','鸟':'n','贝':'m','见':'n','示':'r','羊':'b',
               '矛':'m','臣':'r','丌':'r','コ':'e','亍':'t','𠃋':'u','𠂈':'p'})
# Reusable geometric expansions. These rewrite shapes into components, not
# output symbols. Includes opaque leaves and structures IDS classifies differently.
pieces={
    '彳':'丿丨','礻':'二小','疒':'广冫','革':'廿中','見':'目儿','頁':'丅貝','页':'丅贝',
    '黑':'四灬','馬':'門灬','鳥':'勹灬','魚':'月灬','非':'〢三三',
    '白':'丿日','自':'丿目','艮':'彐𧘇','𧘇':'長','牙':'匚丿','戈':'丶乂',
    '犬':'大丶','犭':'勹丿','毛':'千乚','束':'十中','缶':'午凵','申':'日丨',
    '石':'厂口','且':'目一','穴':'宀八','谷':'八人口','角':'勹月丨','齒':'止凵',
    '鬼':'丿田儿厶','衣':'亠長','走':'土龰','殳':'几又','里':'田一','隶':'彐水',
    '包':'勹巳','皮':'丿又','民':'尸七','欠':'勹人','丹':'冂丶一','巨':'匚コ',
    '雨':'冂冫冫','乍':'𠂉卜','光':'小一儿','弔':'弓丨','本':'木一','夬':'乛大',
    '片':'丿丨乛','母':'毋冫','毋':'四丿','重':'千里','耂':'土丿','老':'耂匕',
    '禾':'丿木','朱':'牛八','夫':'二人','天':'干乀',
    '夭':'丿大','爪':'丿丨乀','其':'甘八','勺':'勹丶','豕':'一𧰨','丰':'三丨',
    '足':'口龰','貝':'目八','斤':'𠂆丅','東':'木日','業':'业羊木','豸':'爫彡',
    '肉':'冂人人','甫':'十月丶','斥':'斤丶',
    '甲':'口十','凹':'冂一','用':'月丨','于':'一丁',
    '示':'二小','長':'三𧘇','攵':'𠂉乂','世':'廿乚','炎':'火火',
    '戊':'厂戈','壬':'丿士','丘':'𠂆一','爾':'一冂乂乂','犮':'𠂇又丶','皿':'冂一'}
# A single supplementary key after one or two roots. Stroke shape takes
# precedence over raw stroke direction. For an unfamiliar shape recurse to
# the final component; abstain if an indispensable part is unresolved.
endings={
'a':'丶心寸雨玉亦下夕犬凡卜舟于',
'e':'一二三工土士王金生女隹佳止且耳鱼鸟马五立白日月甘午丘亙本',
'i':'丨亅刂門门山巾中斤鬥甲申丌川竹阝丩',
'j':'十干千子牛車车早井手才半羊',
'k':'弓丂',
'l':'几儿匕也九比毛巴七乚己巳已亡尹',
'n':'㇏乀乁人入八木禾米大水火夫辶廴長又欠瓜東束食豕',
'o':'口目田囗四西由言石谷豆古回酉皿',
'p':'丿刀力少身乃片彡',
'x':'文攵夂夊乂父交皮𠂇',
'y':'乛𠃌方尸戶户勹冂冖宀',
'z':'乙'}
ending={c:k for k,cs in endings.items() for c in cs}
ending.update({'月':'e','女':'e','田':'o','口':'o','中':'i','寸':'a','車':'j',
               '小':'a','手':'j','爪':'n','米':'n','立':'e','足':'n','竹':'i',
               '日':'e','示':'a','牙':'p','夕':'a','下':'a','雨':'a','牛':'j',
               '鳥':'a','馬':'a','魚':'a','且':'e','氏':'l','乍':'e','斗':'j'})
digits=set('〇一二三四五六七八九十')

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
def parse(expr,i=0):
    c=expr[i]
    n=3 if c in '⿲⿳' else 2 if '\u2ff0'<=c<='\u2ffb' else 0
    if not n:return c,i+1
    a=[];i+=1
    for _ in range(n):
        node,i=parse(expr,i);a.append(node)
    if c=='⿺' and a[0] in ('辶','廴','辵'):a.reverse()
    return tuple(a),i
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

# B2. Refinements to primitive families and visual allographs, not whole-character codes.
extra={
'a':'亼亽','b':'㠯','c':'𠃜䖝𫩏襾','d':'𠂎','e':'𦘒肀聿⺻𫜹习與𠀉屯屲ユ',
'f':'𠂋丰飛飞𠤎','g':'𦥑丩','i':'𠄌','j':'癶𠀎夬𠂔',
'k':'壬𡈼黃黄𧘇𣂑','l':'⺄辛耒丽','m':'釆且𠕁𰀪','n':'角⺆⺈',
'o':'亞亚亜毌','p':'至卜㇓','q':'里𭠍𰀁丈犭兼曲','r':'𠘨爾尢尣⺀冫龷',
's':'𠂒㐄𣥂','t':'𠫓𣎳','u':'永予于才𠚕','v':'鬼髟',
'w':'幺乡巫氶','x':'黽𩙿𡿨ス','y':'㇇𠃑','z':'丸卂'}
family.update({c:k for k,cs in extra.items() for c in cs})
# Particular visual components are better described by smaller roots when used
# inside larger shapes. Prior B1 readings remain eligible as independent alternatives.
for c in '鳥示羊非亍勿足彳乍禺未龹弋長':family.pop(c,None)
# A component's final shape is distinct from its primary key, especially for
# crossings, hooks and enclosures. These fallback endings apply recursively.
tails={
'a':'不乎虫歹冫⺀厶⺗糸幺亦瓦下凡釒⺌丷𠃋卜衤雨云灬及禺',
'e':'彐彑三コ丑互且与上臼工言甘臣𦥑⺼牜立里壬王生非止士正鸟丘女聿',
'i':'亍丁丅川山巾門卩平丩㐄甲申而弗阜开廾刂冎',
'j':'丰羊牛車十干千井卅辛午扌手斗爿年升于角',
'k':'弓丂㇉与马','l':'匚凵巛乚乇世巴毛比巳己匕亡㔾儿见也尢',
'n':'來来未末又贝大夫乀入人央東束食木火水朩长尺夾夹辶瓜眾豕龰足走爪爫永',
'o':'田口目罒皿西回圓曲四网言囗豆酉','p':'乡力刀乃牙勿矛久厂广丿彡𠂆片戶户',
'x':'我乂㐅史夂夊文攵父丈皮夬戈犭友叉','y':'冖冂宀勹方尸㇇龴了习𠃌⺆',
'z':'九乙丸乞气⺄'}
for k,cs in tails.items():
    for c in cs:ending.setdefault(c,k)
ending.update({c:k for k,cs in {
    'a':'虫禺乎不及厶糸幺瓦小灬','e':'日女王士土止生壬且里彐聿耳臼',
    'i':'丁斤川門山巾阝申甲刂矛冊册','j':'午牛干千手子十平辛于丰車井羊升斗角',
    'n':'來未尺央人水木禾足','o':'田口目言四西酉','p':'刀力彡牙乃',
    'x':'我史文夂攵乂戈','y':'㇇方今勹','z':'九乙丸'}.items() for c in cs})
for k,cs in {'e':'亞亚亜廿孑刁纟钅匸毌襾',
             'i':'亻丬卝了','l':'黽虍疋讠饣','o':'曰㠯訁','a':'兼飛飞癶忄氵糹',
             'n':'𧰨','p':'𣥂','j':'𰀁'}.items():
    for c in cs:ending[c]=k
# Geometric expansions of recurring opaque components. Never assign a value
# to a circled stroke-count marker: two unknown strokes are not a single shape.
rewrites={
    '戈':'丶𭠍','弋':'丶𠄌','戊':'丶厂𭠍','戉':'丶乚𭠍','幾':'幺幺戈人','成':'戊乛',
    '白':'丿日','自':'丿目','艮':'日𧘇','良':'丶艮','長':'三𧘇','镸':'一厶',
    '鳥':'勹灬','烏':'幺灬','島':'勹山','梟':'勹木','魚':'勹田灬',
    '黑':'田灬','馬':'門灬','彳':'彡丨','亍':'一丁','行':'彳丁','示':'二小',
    '礻':'二小','非':'〢三三','羊':'丷王','𦍌':'丷王','勿':'勹彡','足':'口龰',
    '乍':'𠂉上','用':'月丨','禺':'田冂厶','禸':'冂厶','未':'一木','末':'木一','龹':'丷大',
    '母':'毌冫','每':'𠂉母','旦':'日一','早':'日十','走':'土龰','直':'十目乚','耂':'土丿',
    '元':'二儿','天':'干乀','夫':'二人','重':'千里','出':'山山','東':'十日小','果':'田木',
    '辰':'厂二𧘇','南':'十冂丷干','主':'丶王','爭':'爫彐亅','𡗗':'丰乀','申':'日丨',
    '𫝀':'乛一','𭕄':'小','𠂤':'丿㠯','㐆':'丿彐勹','丏':'丅乚乛',
    '业':'〢丷一','業':'业丷木','龍':'立月匕三','骨':'冎月','北':'爿匕','免':'𠂊口儿',
    '婁':'中一口女','甚':'甘匹','留':'𠂎刀田','叚':'尸二コ又','亦':'亠丿丨八',
    '祭':'癶示','鼠':'臼乚丶丶乚丶丶乀','齊':'亠刀丫丿丿二丨','赤':'土丿丨八',
    '垂':'千艹一','囬':'囗〢二','專':'十日厶寸','之':'丶乛乀','郎':'丶彐阝',
    '華':'艹一艹十','段':'𠀉殳','典':'冊八','即':'彐卩','既':'彐旡','惠':'十日厶心',
    '焉':'正勹灬','畢':'田艹十','帶':'廿儿冖巾','卬':'丿乚卩','𡬠':'彐寸',
    '㥑':'丅目冖心','虛':'虍业','存':'𠂇丨子','在':'𠂇丨土','𠂢':'𠂆𧘇',
    '巤':'巛囗乂乚乀','鼎':'目爿片','雋':'隹冂','朗':'丶彐月','劉':'𠂎刀金刂',
    '印':'𠀉卩','延':'丿止廴','旅':'方𠂉𧘇','貿':'𠂎刀貝','卿':'𠂎彐卩',
    '𦥯':'𦥑爻冖','興':'𦥑同一八','兆':'儿冫冫','冉':'冂土',
    '柬':'木囗丷','旡':'匚儿','冘':'冖儿','朿':'木冂','卌':'廿〢','熏':'千黑',
    '禹':'丿口禸','肅':'聿爿片','疌':'一彐龰','兂':'匚儿','以':'乚丶人',
    '為':'爫勹灬','爲':'爫勹灬','𠃓':'乛彡','𦣞':'匚口丨',
    '齿':'止凵','州':'川丶丶丶','头':'冫大','曳':'日丿乚','円':'冂上','韦':'二勹丨',
    '𤴔':'乛止','乐':'丿乚小','丐':'一卜乛','东':'七小','专':'二厶','发':'丿友丶',
    '事':'一口彐亅','年':'𠂉干丨','为':'丶力丶','凸':'上凵','乘':'禾北',
    '𠁁':'二彐一','孓':'了乀','乜':'乛乚',
    '亙':'一夕一','兜':'卬白儿','兎':'丿口儿丶','乗':'千廿木',
    '丱':'凵〢','卍':'乚十乛','卐':'乛十乚','丣':'一卯','承':'了三乀','戞':'丅目冖戈',
    '羲':'𦍌禾丂戈','班':'王刀王','辨':'辛刀辛','袅':'鸟衣','裊':'勹衣','臦':'臣臣',
    '龜':'勹黽','肃':'肀八丿丨','粛':'肀米丿丨','乌':'勹一','凫':'鸟几','岛':'鸟山',
    '枭':'鸟木','书':'乛乛丨丶','丝':'幺幺一','严':'一业厂','𫠣':'七八','乑':'丿彡乀',
    '𢇇':'幺幺丱','郷':'乡彐阝','廄':'广彐殳','詧':'癶言','豋':'癶豆','鳬':'勹几',
    '亊':'一丷彐亅','𢇍':'幺幺一幺幺','舃':'臼勹灬','𢦏':'十戈','㐁':'一囚',
    '壷':'士冖由一','髙':'亠〢二冋','亷':'亠兼丿','崋':'山一艹十','赱':'土丷乀'}
# Nested IDS nodes: merge structural shapes even if IDS left them unnamed.
clusters={'⿻二丨':'𰀁','⿱人一':'亼','⿰𠄌⿺乀丿':'𧘇','⿱丷王':'𦍌',
          '⿰③刀':'𠂎刀','⿱丶⑤':'丶彐',
          '⿻戈𢆶':'𢆶戈','⿱𠂉④':'𠂉𧘇',
          '⿱𦘒一':'聿','⿴𠂊冫':'夕','⿻三人':'丰乀','⿴且一':'目乚'}

def parse_shape(expr,i=0):
    start=i
    c=expr[i]; i+=1
    n=3 if c in '⿲⿳' else 2 if '\u2ff0'<=c<='\u2ffb' else 0
    if not n:return c,i
    parts=[]
    for _ in range(n):
        p,i=parse_shape(expr,i)
        parts.append(p)
    compact=clusters.get(expr[start:i])
    if compact:return compact if len(compact)==1 else tuple(compact),i
    if c=='⿺' and parts[0] in ('辶','廴','辵'):parts.reverse()
    return tuple(parts),i

UNKNOWN='?'
structural=[]
if four_keys:
    visible={}
    exec(compile((D/'visible.py').read_bytes(),'visible.py','exec'),visible)
    streams=[]
def refined(region):
    @functools.lru_cache(None)
    def splits(t,ids_only=False):
        if type(t)==tuple:return [t]
        records=[]
        if not ids_only and t in rewrites:records.append(tuple(rewrites[t]))
        # Try unnamed substructures and local glyph forms first, then other IDS.
        for expr,tag in sorted(ids.get(t,()),key=lambda p:0 if region in p[1] else 1 if not p[1] else 2):
            if ids_only and expr in clusters:continue  # whole-node rewrite loses the IDS boundary
            try:tree,i=parse_shape(expr)
            except IndexError:continue
            if i==len(expr) and tree!=t:records.append(tree if type(tree)==tuple else (tree,))
        if not ids_only and t in pieces and t not in pieces[t]:records.append(tuple(pieces[t]))
        return list(dict.fromkeys(records))

    @functools.lru_cache(None)
    def derive(t,depth):
        if not depth:return ()
        results=[]
        if t in family:results.append((0,t))
        for i,ps in enumerate(splits(t)):
            options=[derive(x,depth-1) for x in ps]
            if not all(options):continue
            # Larger intact roots take precedence; alternatives are bounded per node.
            penalty=(2 if t in family else 0)+i
            for group in itertools.product(*options):
                cost=penalty+sum(d for d,_ in group)
                parts=''.join(x for _,x in group)
                results.append((cost,parts))
        if not results:return ((8,UNKNOWN),)
        unique={}
        for cost,parts in sorted(results,key=lambda x:(x[0],len(x[1]))):
            key=''.join(family.get(x,UNKNOWN) for x in parts)
            unique.setdefault(key,(cost,parts))
            if len(unique)==3:break
        return tuple(unique.values())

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
