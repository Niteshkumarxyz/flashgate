import numpy as np, torch, torch.nn as nn, torch.nn.functional as F
from mlxtend.data import mnist_data
torch.manual_seed(1); np.random.seed(1); torch.set_num_threads(2)
X,y=mnist_data(); X=X.reshape(-1,28,28).astype(np.float32)
idx=np.concatenate([np.random.permutation(np.where(y==k)[0]) for k in range(10)]).reshape(10,500)
te=idx[:,:100].ravel(); tr=idx[:,100:].ravel()
# input as int8: pixel>>1  -> 0..127
Xi=(X.astype(np.int32)>>1).astype(np.float32)/64.0
Xt=torch.tensor(Xi[tr])[:,None]; Yt=torch.tensor(y[tr]).long(); Xe=torch.tensor(Xi[te])[:,None]; Ye=torch.tensor(y[te]).long()
class Net(nn.Module):
    def __init__(s):
        super().__init__(); s.c1=nn.Conv2d(1,8,3,stride=2,padding=1); s.c2=nn.Conv2d(8,16,3,stride=2,padding=1); s.c3=nn.Conv2d(16,32,3,stride=2,padding=1); s.f1=nn.Linear(512,64); s.f2=nn.Linear(64,10)
    def forward(s,x,drop=0.0):
        x=F.relu(s.c1(x)); x=F.relu(s.c2(x)); x=F.relu(s.c3(x)); x=x.flatten(1); x=F.dropout(x,drop,s.training); x=F.relu(s.f1(x)); return s.f2(x)
net=Net(); opt=torch.optim.Adam(net.parameters(),2e-3,weight_decay=1e-4); E=40; n=len(Xt); sch=torch.optim.lr_scheduler.OneCycleLR(opt,4e-3,total_steps=E*(n//64+1))
def aug(x):
    dx,dy=np.random.randint(-2,3,2); return torch.roll(x,(int(dx),int(dy)),(2,3))
for ep in range(E):
    net.train(); p=torch.randperm(n)
    for i in range(0,n,64):
        b=p[i:i+64]; opt.zero_grad(); l=F.cross_entropy(net(aug(Xt[b]),.3),Yt[b]); l.backward(); opt.step(); sch.step()
net.eval(); 
with torch.no_grad(): print("float test acc",(net(Xe).argmax(1)==Ye).float().mean().item())
torch.save(net.state_dict(),"cnn.pt"); np.savez("cnn_data.npz",tr=tr,te=te)
# ---- integer version: weights int8 per layer, activations 0..127, requantized by multiplier and shift
sd={k:v.numpy() for k,v in net.state_dict().items()}
acts={}
with torch.no_grad():
    x=Xt; 
    for nme,l in (("c1",net.c1),("c2",net.c2),("c3",net.c3)): x=F.relu(l(x)); acts[nme]=x
    x=x.flatten(1); acts["f1"]=F.relu(net.f1(x))
sa={"in":1/64.0}
for k,v in acts.items(): sa[k]=float(np.percentile(v.numpy(),99.95))/127
q={}; prev="in"
for k in ("c1","c2","c3","f1","f2"):
    W=sd[k+".weight"]; sw=np.abs(W).max()/127; q[k]=dict(W=np.clip(np.round(W/sw),-127,127).astype(np.int8),B=np.round(sd[k+".bias"]/(sw*sa[prev])).astype(np.int32))
    if k!="f2":
        r=sw*sa[prev]/sa[k]; s=0
        while r*(1<<(s+1))<256 and s<24: s+=1
        q[k]["M"]=int(round(r*(1<<s))); q[k]["S"]=s
    prev=k
def infer(img):
    x=img.astype(np.int64)[None]
    for k in ("c1","c2","c3"):
        W=q[k]["W"].astype(np.int64); H=x.shape[1]; o=(H+1)//2; p=np.pad(x,((0,0),(1,1),(1,1))); out=np.zeros((W.shape[0],o,o),np.int64)
        for a in range(o):
            for b in range(o): out[:,a,b]=np.tensordot(W,p[:,2*a:2*a+3,2*b:2*b+3],3)+q[k]["B"]
        out=(out*q[k]["M"]+(1<<(q[k]["S"]-1)))>>q[k]["S"]; x=np.clip(out,0,127); assert np.abs(out).max()<2**31
    v=x.ravel(); h=q["f1"]["W"].astype(np.int64)@v+q["f1"]["B"]; h=np.clip((h*q["f1"]["M"]+(1<<(q["f1"]["S"]-1)))>>q["f1"]["S"],0,127)
    return q["f2"]["W"].astype(np.int64)@h+q["f2"]["B"]
XI=(X.astype(np.int32)>>1); pr=np.array([infer(XI[i]).argmax() for i in te]); print("integer test acc",(pr==y[te]).mean())
macs=14*14*8*9*1+7*7*16*9*8+4*4*32*9*16+512*64+640; print("MACs",macs,"weights",sum(v["W"].size for v in q.values()))
sel=np.concatenate([np.arange(k*100,k*100+4) for k in range(10)]); 
def arr(n,a,t,per=24):
    a=a.ravel(); s=f"static const {t} {n}[{a.size}] CNN_WEIGHT_ATTR = {{\n"
    return s+"\n".join(",".join(map(str,a[i:i+per]))+"," for i in range(0,a.size,per))+"\n};\n"
h="// 28x28 -> conv 8 -> conv 16 -> conv 32 -> dense 64 -> dense 10, 8-bit integers. Trained on the 5000-image MNIST subset of mlxtend.\n#pragma once\n#include <stdint.h>\n#ifndef CNN_WEIGHT_ATTR\n#define CNN_WEIGHT_ATTR\n#endif\n"
for k in q:
    h+=arr("CN_W_"+k,q[k]["W"],"int8_t")+arr("CN_B_"+k,q[k]["B"],"int32_t")
    if "M" in q[k]: h+=f"#define CN_M_{k} {q[k]['M']}\n#define CN_S_{k} {q[k]['S']}\n"
h+=f"#define CN_NT {len(sel)}\n"+arr("CN_TX",XI[te[sel]].astype(np.int8),"int8_t",28)+arr("CN_TREF",pr[sel].astype(np.uint8),"uint8_t")+arr("CN_TTRUE",y[te[sel]].astype(np.uint8),"uint8_t")
open("cnn_model.h","w").write(h); print("header bytes",len(h),"board test right",(pr[sel]==y[te[sel]]).sum(),"of",len(sel))
print({k:(q[k].get("M"),q[k].get("S"),int(np.abs(q[k]["B"]).max())) for k in q})
