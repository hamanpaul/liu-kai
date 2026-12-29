"""Geometric features over ordered stroke medians. Coordinates increase upwards."""
from collections import defaultdict
from functools import lru_cache
from math import hypot

def delta(p,q):
    return q[0]-p[0],q[1]-p[1]
def length(v):return hypot(*v)
def cross(u,v):return u[0]*v[1]-u[1]*v[0]
def along(p,v,t):return (p[0]+v[0]*t,p[1]+v[1]*t)

def resample(path,n=5):
    spans=[(p,delta(p,q)) for p,q in zip(path,path[1:]) if p!=q]
    if not spans:return tuple([tuple(path[0])]*n)
    total=sum(length(v) for _,v in spans)
    out=[tuple(path[0])]
    for i in range(1,n-1):
        distance=total*i/(n-1)
        for p,v in spans:
            size=length(v)
            if distance<=size:
                out.append(along(p,v,distance/size))
                break
            distance-=size
    return (*out,tuple(path[-1]))

def direction(p):
    dx,dy=delta(p[0],p[-1])
    if abs(dx)>2*abs(dy):return 'h'
    if abs(dy)>2*abs(dx):return 'v'
    return 'p' if dx<0 else 'n'

def crossing(a,b):
    # A contact at an endpoint is not a through-stroke. Coordinates are in
    # glyph units, not screen pixels. Reject near-parallel segments.
    for p,q in zip(a,a[1:]):
        u=delta(p,q)
        for r,s in zip(b,b[1:]):
            v=delta(r,s);den=cross(u,v)
            if not den or abs(den)<0.42*length(u)*length(v):continue
            w=delta(p,r)
            x,y=cross(w,v)/den,cross(w,u)/den
            if not (0<=x<=1 and 0<=y<=1):continue
            hit=along(p,u,x)
            if min(length(delta(hit,z)) for z in (a[0],a[-1],b[0],b[-1]))<38:continue
            return 'j' if {direction((p,q)),direction((r,s))}=={'h','v'} else 'x'
    return ''

def tail(paths):
    last=paths[-1]
    for prev in reversed(paths[-5:-1]):
        hit=crossing(last,prev)
        if hit:return hit
    kind=direction(last)
    size=length(delta(last[0],last[-1]))
    arc=sum(length(delta(x,y)) for x,y in zip(last,last[1:]))
    if kind=='h' and len(paths)>=3 and size>125 and arc<size*1.18:
        left,right=paths[-3:-1]
        if (direction(left)=='v' and length(delta(left[-1],last[0]))<110
                and length(delta(right[-1],last[-1]))<120
                and right[0][1]-right[-1][1]>85 and right[-1][0]-right[0][0]>80):
            return 'o'
    if arc>1.38*size:
        a,b=direction(last[:2]),direction(last[-2:])
        if a=='v' and b=='h':return 'l'
        if a=='h' and b in 'vp':return 'y'
        if a=='v' and b in 'vp':return 'i'
        return ''
    if kind=='n' and size<240:return 'a'
    return {'h':'e','v':'i','p':'p','n':'n'}[kind]

def descriptor(paths):
    xs,ys=zip(*(pt for path in paths for pt in path))
    x,y=min(xs),min(ys)
    # Compressions of the same root in left/right and upper/lower compounds.
    w,h=max(70,max(xs)-x),max(70,max(ys)-y)
    return tuple(a for path in paths for u,v in path for a in ((u-x)/w,(v-y)/h))

def signature(paths):
    return tuple(direction(p) for p in paths)

class Segmenter:
    def __init__(self,medians,primitives):
        self.bank=defaultdict(list)
        for ch in sorted(primitives):
            paths=medians.get(ch)
            if paths and 2<=len(paths)<=12:
                self.bank[signature(paths)].append((descriptor(paths),ch))
        self.primitives=primitives

    def best(self,paths):
        candidates=self.bank.get(signature(paths))
        if not candidates:return None
        query=descriptor(paths)
        error,ch=min((sum((a-b)**2 for a,b in zip(query,model))/len(query),c)
                     for model,c in candidates)
        # A left radical often turns the rightward sweep into a short dot.
        # Keep a whole four-stroke shape competitive with a 3+1 split.
        if error>(0.019 if len(paths)>=4 else 0.012):return None
        return error,ch

    def split(self,paths,enclosed=False):
        if not 3<=len(paths)<=24:return None
        if enclosed:
            # For a box written with its bottom stroke last, the first two
            # strokes plus the closing one belong to a single primitive.
            if len(paths)<5 or direction(paths[-1])!='h':return None
            prefix='囗';paths=paths[2:-1]
        else:prefix=''
        n=len(paths)
        edges=defaultdict(list)
        for i in range(n):
            for j in range(i+2,min(i+12,n)+1):
                match=self.best(paths[i:j])
                if match:
                    error,c=match
                    edges[i].append((j,c,0.4+error*min(18*(j-i),65)))
            t=tail(paths[i:i+1])
            if t in 'aeinp' and t:
                c={'a':'丶','e':'一','i':'丨','n':'乀','p':'丿'}[t]
                edges[i].append((i+1,c,1.6))
        # Never split through a crossing just to get a cheap one-stroke match.
        breaks=[0]*(n+1)
        for i in range(n):
            for j in range(i+1,n):
                if crossing(paths[i],paths[j]):
                    for b in range(i+1,j+1):breaks[b]+=1
        @lru_cache(None)
        def visit(i,singles):
            if i==n:return (0,'')
            options=[]
            for j,c,penalty in edges[i]:
                single=j==i+1
                if single and singles:continue
                more=visit(j,singles+single)
                if more is None:continue
                options.append((penalty+more[0]+1.5*breaks[j],c+more[1]))
            return min(options) if options else None
        route=visit(0,0)
        if not route:return None
        cost,roots=route
        if cost>0.51*n+0.50 or len(roots)>6:return None
        return prefix+roots

def tests():
    h=[(0,300),(200,300),(600,300)]
    v=[(350,710),(350,0)]
    assert crossing(h,v)=='j'
    assert not crossing(h,[(350,300),(350,0)])
    assert tail([[(70,600),(610,0)],[(600,600),(0,0)]])=='x'
    assert tail([v,h])=='j'
    assert tail([[(10,0),(400,0)]])=='e'
    assert tail([[(25,570),(130,460)]])=='a'
    box=[[(20,600),(20,30)],[(30,600),(580,600),(580,30)],[(20,20),(580,20)]]
    assert tail(box)=='o'
    samples=[resample(h),resample(v)]
    seg=Segmenter({'十':samples},{'十':'j'})
    separate=[[(x+780,y+10) for x,y in p] for p in samples]
    assert seg.split(samples+separate)=='十十'
    assert seg.split([*box[:2],*samples,box[2]],True)=='囗十'
    assert not seg.split([])
