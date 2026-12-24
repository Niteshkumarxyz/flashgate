# Runs all simulations of the paper. usage: python3 run_all.py <output folder> <processes>
# Needs gcc. Every run has a fixed seed, so the numbers can be reproduced.
import os,sys,subprocess,csv,collections,time
from concurrent.futures import ThreadPoolExecutor
out=os.path.abspath(sys.argv[1]); np_=int(sys.argv[2]); here=os.path.dirname(os.path.abspath(__file__)); os.makedirs(out,exist_ok=True); tmp=os.environ.get('TMPDIR','/tmp')+'/sim4_runs'; os.makedirs(tmp,exist_ok=True)
exe=tmp+'/sim4'; subprocess.run(['gcc','-O3','-march=native','-w','-o',exe,here+'/sim4.c','-lm'],check=True)
J={'s':('500','600'),'e':('150','200')}                                   # largest early start of the jobs, value of J in the gate
jobs=[]
def add(tag,env,args,csvout=None,stdout=None): jobs.append((tag,env,args,csvout,stdout))
for chip in 'se':
    jr,jg=J[chip]
    for psp,n in (('0','40000'),('0.5','20000'),('1','20000')): add('theorems',dict(JR=jr,JG=jg),['check',n,chip,psp,'1'],f'c1_{chip}_{psp}.csv')
    for psp,n in (('0','40000'),('0.5','20000')): add('theorems',dict(JR=jr,JG=jg),['check',n,chip,psp,'2'],f'c2_{chip}_{psp}.csv')
    for psp,n in (('0','10000'),('0.5','10000'),('1','10000')): add('tolerance',dict(JR=jr,JG=jg,MODE='7'),['check',n,chip,psp,'1'])
    for psp,n in (('0','10000'),('0.5','5000')): add('gate without J',dict(JR=jr,JG='0'),['check',n,chip,psp,'1']); add('gap rule without J',dict(JR=jr,JG='0',MODE='5'),['check',n,chip,psp,'1'])
    for psp in ('0','0.5'): add('speed',dict(JR=jr,JG=jg),['speed','4000',chip,psp],None,f'speed_{chip}_{psp}.csv')
    add('requests',dict(JR=jr,JG=jg,DUMP='1'),['check','200',chip,'0','1'],None,f'requests_{chip}.txt')
def one(j):
    tag,env,args,c,so=j; t=time.time(); a=[exe]+args+([tmp+'/'+c] if c else []); e=dict(os.environ); e.update(env)
    r=subprocess.run(a,env=e,capture_output=True,text=True); assert r.returncode==0,(a,r.stderr[:300])
    if so: open((out if so.startswith('speed') else tmp)+'/'+so,'w').write(r.stdout)
    last=[l for l in r.stdout.split('\n') if l.startswith('check cores')]
    return tag,' '.join(f'{k}={v}' for k,v in env.items()),' '.join(args),last[0] if last else f'{len(r.stdout.splitlines())} lines',round(time.time()-t)
jobs.sort(key=lambda j:-(int(j[2][1])*(1 if j[2][3]=='0' else 2) if j[2][0]=='check' else 0))
with ThreadPoolExecutor(np_) as ex: res=list(ex.map(one,jobs))
with open(out+'/summary.txt','w') as f:
    for r in sorted(res): f.write(' | '.join(map(str,r[:4]))+'\n')
# share of the sets that meet the condition of Theorem 2, periodic tasks on one core, per tenth of utilization
with open(out+'/share_by_utilization.csv','w') as f:
    f.write('chip,utilization,share,sets\n')
    for chip in 'se':
        g=collections.defaultdict(lambda:[0,0]); w=[0,0]
        for x in csv.reader(open(f'{tmp}/c1_{chip}_0.csv')):
            u=float(x[4]); c=int(x[6]) and int(x[7])>0; b=min(max(round(u*10),1),9); g[b][0]+=1; g[b][1]+=bool(c)
            if .10<=u<=.75: w[0]+=1; w[1]+=bool(c)
        for b in sorted(g): f.write(f'{chip},{b/10:.1f},{g[b][1]/g[b][0]:.4f},{g[b][0]}\n')
        f.write(f'{chip},0.10 to 0.75,{w[1]/w[0]:.4f},{w[0]}\n')
with open(out+'/requests.csv','w') as f:
    f.write('chip,time_us,bound_us\n')
    for chip in 'se':
        for l in open(f'{tmp}/requests_{chip}.txt'):
            if l.startswith('pt,'): f.write(chip+','+l[3:])
print('done',len(res),'calls, longest',max(r[4] for r in res),'s')
