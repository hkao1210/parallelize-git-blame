"""Depth model check (paper RQ2): L/t from stock profiles vs the first depth with 90% of diffs ready.
Run: python -m bench.depth_model [k]   (default k=2, as in the paper)."""
import json,math,statistics as stt,sys
grid=[8,16,64,256,1024]
pts=[]
for repo in ['sqlite','linux','llvm-project']:
  for st in ['none','bloom']:
    prof={p['workload']:p for p in json.load(open(f'results/eval/profile/{repo}_{st}.json'))}
    d=json.load(open(f'results/eval/depth/{repo}_{st}.json'))
    for w,p in prof.items():
        xd=p['diff_hunks_total']-p['blame_chunk_cb']
        L=xd/p['diff_hunks_total_calls']
        t_new=(p['cmd_total']-xd)/p['find_origin_calls']
        obs=None; best=None; bs=0; ready={}
        for dep in grid:
            r=[x for x in d if x['workload']==w and x['depth']==dep and x['build']!='stock' and x['threads']==4][0]
            c=r['counters']; needed=c['hit']+c['waited']+c['stolen']+c['missed']
            ready[dep]=c['hit']/needed
            if dep==16: t_old=r['median_ms']/c['lookahead_steps']
            if obs is None and ready[dep]>=0.9: obs=dep
            if r['speedup_vs_stock']>bs: bs=r['speedup_vs_stock']; best=dep
        pts.append(dict(repo=repo,st=st,w=w.split(':')[1],Lt=L/t_new,Lt_old=L/t_old,obs=obs,best=best,L=L,t=t_new))
def pred(m,k): return next((g for g in grid if g>=k*m),1024)
def score(ps,k): return sum(pred(p['Lt'],k)==p['obs'] for p in ps)
ks=[1,1.5,2,3,4,6,8,12,16]
print('all-data k scan:',[(k,score(pts,k),sum(abs(grid.index(p['obs'])-grid.index(pred(p['Lt'],k)))<=1 for p in pts)) for k in ks])
# leave one repository out
tot=0
for test in ['sqlite','linux','llvm-project']:
    tr=[p for p in pts if p['repo']!=test]; te=[p for p in pts if p['repo']==test]
    k=max(ks,key=lambda k:(score(tr,k),-abs(math.log(k/3))))
    s=score(te,k); tot+=s; print('test',test,'k',k,'exact',s,'of',len(te))
print('LORO exact total',tot,'of',len(pts))
def rank(v):
    s=sorted(range(len(v)),key=lambda i:v[i]); r=[0]*len(v); i=0
    while i<len(s):
        j=i
        while j+1<len(s) and v[s[j+1]]==v[s[i]]: j+=1
        for q in range(i,j+1): r[s[q]]=(i+j)/2
        i=j+1
    return r
def sp(a,b):
    a=rank(a);b=rank(b);ma,mb=stt.mean(a),stt.mean(b)
    return sum((x-ma)*(y-mb) for x,y in zip(a,b))/math.sqrt(sum((x-ma)**2 for x in a)*sum((y-mb)**2 for y in b))
print('spearman new',round(sp([p['Lt'] for p in pts],[p['obs'] for p in pts]),2),'old',round(sp([p['Lt_old'] for p in pts],[p['obs'] for p in pts]),2))
for st in ['none','bloom']:
    ps=[p for p in pts if p['st']==st]; print(st,'spearman',round(sp([p['Lt'] for p in ps],[p['obs'] for p in ps]),2))
print('Lt range',round(min(p['Lt'] for p in pts),1),round(max(p['Lt'] for p in pts),1))
k=float(sys.argv[1]) if len(sys.argv)>1 else 2
for p in pts:
    pr=pred(p['Lt'],k)
    flag='' if pr==p['obs'] else ' MISS'
    print(f"{p['repo']:12s} {p['st']:5s} {p['w'][-28:]:28s} L/t={p['Lt']:7.1f} old={p['Lt_old']:6.1f} pred={pr:5d} ready90={p['obs']:5d} best={p['best']:5d}{flag}")
print('ready==best',sum(p['obs']==p['best'] for p in pts),'best<ready',sum(p['best']<p['obs'] for p in pts),'best>ready',sum(p['best']>p['obs'] for p in pts))
byw={}
for p in pts: byw.setdefault(p['w'],{})[p['st']]=p['Lt']
print('Lt higher with bloom',sum(v['bloom']>v['none'] for v in byw.values()),'of',len(byw))
