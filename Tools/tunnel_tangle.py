import json,math,sys
d=json.load(open(sys.argv[1],encoding='utf-8'))
lat0,lon0=43.7318,7.4211; RAD=float(sys.argv[2]) if len(sys.argv)>2 else 200
xy=lambda q:((q[1]-lon0)*80400,(q[0]-lat0)*110574)
R={}
for p in d['pieces']:
  for r in p['roads']: R[r['id']]=r
def dense(r):
  P=[(*xy(q),q[2]) for q in r['points']];out=[];s=0
  for a,b in zip(P,P[1:]):
    L=math.hypot(b[0]-a[0],b[1]-a[1]);n=max(1,int(L))
    for i in range(n): t=i/n;out.append((a[0]+(b[0]-a[0])*t,a[1]+(b[1]-a[1])*t,a[2]+(b[2]-a[2])*t,s+L*t))
    s+=L
  out.append((*P[-1],s));return out
ids=[i for i,r in R.items() if any(math.hypot(*xy(q)[:2])<RAD for q in r['points'])]
D={i:dense(R[i]) for i in ids}
tot=0
for ai,a in enumerate(ids):
  for b in ids[ai+1:]:
    ra,rb=R[a],R[b]
    if not (ra['tunnel'] or rb['tunnel']): continue
    lim=ra['half']+rb['half'];bad=[]
    for p in D[a]:
      bq=min(D[b],key=lambda q:(p[0]-q[0])**2+(p[1]-q[1])**2)
      h=math.hypot(p[0]-bq[0],p[1]-bq[1])
      if h<lim-0.5:
        dz=abs(p[2]-bq[2])
        if 0.3<dz<4.6: bad.append((p[3],dz,h))
    if bad:
      tot+=len(bad)
      print('%4d %-22s | %4d %-22s : %d m tangled, %.1f-%.1f m apart in height, %.1f-%.1f m sideways'%(a,ra['name'][7:29],b,rb['name'][7:29],len(bad),min(x[1] for x in bad),max(x[1] for x in bad),min(x[2] for x in bad),max(x[2] for x in bad)))
print('total tangled metres',tot)
