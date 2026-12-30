"""Read-only benchmark against the reference AFTER a reproducible freeze."""
from pathlib import Path
import hashlib,json,collections,os,sys
from itertools import combinations
root=Path(__file__).resolve().parent
def require(x,msg):
    if not x:raise ValueError(msg)
def sha(p):return hashlib.sha256(p.read_bytes()).hexdigest()
def frozen():
    data=Path('first/freeze.json')
    require(sha(data)=='6b773f9746c5bb14ba5d342a47999d9b08d3806d9e2a2b1d094f94b15fd52a91','B3 freeze')
    manifest=json.loads(data.read_bytes())
    for f,h in manifest['inputs'].items():require(sha(Path('..')/f)==h,f)
    require(sorted(manifest['inputs'])==manifest['reads'],'unexpected inputs')
    for f in ('freeze.json',*manifest['files']):
        p=Path('first')/f
        require(p.read_bytes()==(Path('repeat')/f).read_bytes(),f)
        if f!='freeze.json':require(sha(p)==manifest['files'][f],f)
    return manifest

def read(path):
    rows=collections.defaultdict(list)
    for line in Path(path).read_text(encoding='utf8').splitlines()[1:]:
        s,k,c,*extra=line.split('\t')
        require(c not in rows[s,k],'duplicate')
        rows[s,k].append(c)
    return dict(rows)
def pairs(t):return {(s,k,c) for (s,k),v in t.items() for c in v}
def chars(g):return {(s,c) for s,k,c in g}
def stat(ref,base,table):
    r,b,t=map(pairs,[ref,base,table])
    a=collections.Counter(dict(ref_pairs=len(r),ref_chars=len(chars(r)),ref_keys=len(ref),
        generated=len(t),hit=len(r&t),usable=len(chars(r&t)),new_hits=len((t-b)&r),
        lost_hits=len((b-t)&r),new_chars=len(chars(r&t)-chars(r&b))))
    for key,seq in ref.items():
        old=base.get(key,[])
        pred=table.get(key,[])
        pos=[pred.index(c) for c in seq if c in pred]
        multi=len(seq)>1 and set(seq)==set(pred)
        shared=len(seq)>1 and set(seq)==set(old)==set(pred)
        a.update(top=seq[:1]==pred[:1],full=seq==pred,top_possible=seq[0] in pred,
            top_gain=seq[:1]==pred[:1]!=old[:1],top_loss=seq[:1]==old[:1]!=pred[:1],
            full_gain=seq==pred!=old,full_loss=seq==old!=pred,
            matched=multi,exact_order=multi and seq==pred,shared=shared,shared_exact=shared and seq==pred,
            relative_comparable=len(pos)>=2,relative_ok=len(pos)>=2 and pos==sorted(pos),
            comparisons=len(pos)*(len(pos)-1)//2,inversions=sum(i>j for i,j in combinations(pos,2)))
    return dict(a)
def components(m, truth, base, expanded, compact):
    # Only aggregate counts leave the local comparison. Keep the requested
    # additional Traditional alias separate from the strict historical score.
    expected = dict(truth)
    alias = ('TRADITIONAL','pyy')
    require(alias not in expected, 'changed alias baseline')
    expected[alias] = ['佳']
    out = {}
    for mode in ('ALL', *m['sections']):
        def select(table):
            return {k:v for k,v in table.items() if mode == 'ALL' or k[0] == mode}
        ref, prior, target = map(select, (truth, base, expected))
        scores = out[mode] = {}
        for name, table in (('B3',prior), ('B4',select(expanded)), ('Compact',select(compact))):
            result = scores[name] = stat(ref,prior,table)
            result['extra_keys'] = len(table.keys()-ref.keys())
            result['different_lists'] = len(ref)-result['full']
            result['order_only'] = result['matched']-result['exact_order']
            result['target_differences'] = sum(target.get(k)!=table.get(k) for k in target.keys()|table.keys())
    Path('evaluation.json').write_text(json.dumps(out,indent=2)+'\n',encoding='utf8')

def main():
    os.chdir(root)
    m=frozen()
    base=read('../b2/first/dictionary.tsv')
    new=read('first/dictionary.tsv')
    require(all(new[k][:len(v)]==v for k,v in base.items()),'lost B2 positions')
    if sys.argv[1:]==['b4']:
        folder=Path('../b4/first')
        expanded,compact=read(folder/'dictionary.tsv'),read(folder/'compact.tsv')
        require(all(expanded[k][:len(v)]==v for k,v in new.items()),'lost B3 positions')
    ref=Path(os.environ['LIUKAI_REFERENCE_TSV'])
    require(sha(ref)=='e2457a8f88fbca1f529d8350f25cdd9d1ef2542d287c7c09f76d60d943f73261','baseline')
    truth=read(ref)
    if sys.argv[1:]==['b4']:
        components(m, truth, new, expanded, compact)
        return
    if sys.argv[1:]==['ranking']:
        tables={name:read('../b2/first/'+name+'.tsv') for name in ('plain','blended','layered')}
        plain=tables['plain']
        require(all(pairs(t)==pairs(plain) for t in tables.values()),'B1 candidate membership')
        scores={k:stat(truth,plain,t) for k,t in tables.items()}
        Path('evaluation.json').write_text(json.dumps(scores,indent=2)+'\n',encoding='utf8')
        return
    rules={}
    for row in Path('first/changes.tsv').read_text(encoding='utf8').splitlines()[1:]:
        s,k,c,origin,why=row.split('\t')
        rules[s,k,c]=(origin,why)
    require(pairs(new)-pairs(base)==set(rules),'unaccounted')
    stats={}
    for mode in ('ALL',*m['sections']):
        def select(t):return {j:v for j,v in t.items() if mode=='ALL' or j[0]==mode}
        r,b,n=map(select,[truth,base,new])
        d=stats[mode]={'B2':stat(r,b,b),'B3':stat(r,b,n)}
        for rule in ('geometry','order','short'):
            x={j:[c for c in v if rules.get((*j,c),(rule,))[0]==rule] for j,v in n.items()}
            d[rule]=stat(r,b,{k:v for k,v in x.items() if v})
        require(d['B3']['new_hits']==sum(d[k]['new_hits'] for k in ('geometry','order','short')),'hits')
        print(mode,*(f"{k} {v['hit']}/{v['usable']}/{v['top']}/{v['full']}" for k,v in d.items()))
    require(stats['ALL']['B2']['hit']==28439 and not stats['ALL']['B3']['lost_hits'],'control')
    stats['ALL']['B3']['extra_keys']=len(new.keys()-truth.keys())
    rr=pairs(truth)
    policy=collections.defaultdict(collections.Counter)
    for p,(o,detail) in rules.items():
        if o=='short':policy[detail].update(added=1,hits=p in rr)
    stats['abbreviations']=policy
    print(dict(policy))
    print(stats['ALL']['B3'])
    Path('evaluation.json').write_text(json.dumps(stats,indent=2)+'\n',encoding='utf8')
if __name__=='__main__':main()
