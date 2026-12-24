#!/usr/bin/env python3
"""Recomputes the numbers of the paper from the raw logs and compares them with the printed ones.

usage: python3 paper_numbers.py [results folder] [simulation folder] [folder of the exhaustive check]

Writes evidence.csv next to this script. Each line holds the place in the paper, what the number says, the value printed
in the paper (from paper_values.json), the value from the logs, "yes" if both agree, and the log files behind it.
Needs Python 3 and numpy. The formats of the log lines are described in the HEAD lines of the logs and in results/README.md.
"""
import sys, os, re, csv, json, math, glob, collections, statistics as st
import numpy as np
from decimal import Decimal, ROUND_HALF_UP

HERE = os.path.dirname(os.path.abspath(__file__))
R = sys.argv[1] if len(sys.argv) > 1 else HERE + '/../results'
SIM = sys.argv[2] if len(sys.argv) > 2 else HERE + '/../simulation'
EXH = sys.argv[3] if len(sys.argv) > 3 else HERE + '/../exhaustive_check'
BOARDS = (('s3', 'S3', 'ESP32-S3'), ('esp32', 'E32', 'ESP32'))
OUT, NOTE = [], []

# ---------------------------------------------------------------- reading the logs
_cache = {}
def raw(rel):
    """all lines of a log, split at commas"""
    if rel not in _cache:
        with open(f'{R}/{rel}', encoding='utf-8', errors='replace') as f:
            _cache[rel] = [l.rstrip('\r\n').split(',') for l in f if l.strip() and not l.startswith('#')]
    return _cache[rel]
def rec(files, tag): return [q for f in ([files] if isinstance(files, str) else files) for q in raw(f) if q[0] == tag]
def num(x): return int(x)
def bycond(files):
    """one entry per run: method, load, update speed, tasks"""
    out = []
    for f in ([files] if isinstance(files, str) else files):
        t = collections.defaultdict(list)
        for q in raw(f):
            if q[0] == 'T' and len(q) >= 21: t[q[1]].append(q)
        for q in raw(f):
            if q[0] == 'S' and len(q) >= 21:
                x = t[q[1]]
                out.append(dict(file=f, cond=int(q[1]), exp=q[2], mode=q[3], load=q[4], ms=int(q[5]), kb=int(q[11]) / int(q[5]) * 1000 / 1024, written=int(q[10]), reads=int(q[6]), writes=int(q[7]), slices=int(q[9]),
                                over=int(q[15]), errs=int(q[12]) + int(q[14]), refused=int(q[13]), jobs=sum(int(z[11]) for z in x), missed=sum(int(z[12]) for z in x), tasks=x, wait=int(q[17])))
    return out
def med(v): return float(np.median(v))
def two(x): return str(Decimal(str(x)).quantize(Decimal('0.01' if x < 9.995 else '0.1'), ROUND_HALF_UP))     # 0.145 becomes 0.15
def th(n): return f'{n:,}'
def up(a, b): return -((-a) // b)
def put(place, key, what, value, files):
    OUT.append([place, key, what, str(value), files if isinstance(files, str) else ' '.join(files)])
def put2(place, key, what, f, files):
    """the same number for both boards; f(b) gives the value"""
    for b, e, n in BOARDS: put(place, key.replace('#', e), what + ', ' + n, f(b), [x.replace('#', b) for x in files])

# ---------------------------------------------------------------- Section 4: earlier versions of the gate
t = [q for q in rec('v30/esp32_app_try.csv', 'T') if q[2] == 'app' and q[3] == 'sliced' and q[4] == 'upd' and q[6] == 'P'][0]
put('Section 4', 'V0', 'first version: control jobs missed and run', f'{t[12]} of {th(num(t[11]))}', 'v30/esp32_app_try.csv')
x = [int(q[6]) for b in ('s3', 'esp32') for q in rec(f'v30/{b}_after.csv', 'A')]
put('Section 4', 'PAUSE', 'longest start delay after a decision with the hidden pause of the driver, ms', f'{max(x) / 1000:.1f}', ['v30/s3_after.csv', 'v30/esp32_after.csv'])
def gate(files):
    d = [z for z in bycond(files) if z['mode'] == 'sliced']
    return sum(z['missed'] for z in d), sum(z['jobs'] for z in d), len({z['exp'] for z in d if z['missed']}), len({z['exp'] for z in d})
f2 = [f'v30/s3_random_a{k}.csv' for k in (1, 2, 3)]; v = gate(f2)
for k, w, x in zip(('V1_MISS', 'V1_JOBS', 'V1_SETS', 'V1_ALL'), ('jobs missed', 'jobs', 'sets with a missed job', 'sets'), v): put('Section 4', k, 'second version of the gate, ESP32-S3: ' + w, th(x), f2)
put('Section 4', 'V1_E32', 'second version of the gate, ESP32: jobs missed', gate(['v30/esp32_random_a.csv'])[0], 'v30/esp32_random_a.csv')
f3 = [f'v40/s3_random_a{k}.csv' for k in (1, 2, 3)]; v = gate(f3)
put('Section 4', 'V2_MISS', 'third version of the gate, ESP32-S3: jobs missed', v[0], f3); put('Section 4', 'V2_JOBS', 'third version of the gate, ESP32-S3: jobs', th(v[1]), f3)

# ---------------------------------------------------------------- Table 2
ALL = [f'{d}/{f}' for d in ('v30', 'v40', 'v50', 'v60', 'v70') for f in sorted(os.listdir(f'{R}/{d}')) if f.endswith('.csv')]
for b, e, n in BOARDS:
    c = collections.defaultdict(list); rev = set(); ids = set()
    for f in ALL:
        if not f.split('/')[1].startswith(b + '_'): continue
        for q in raw(f):
            if q[0] == 'C' and len(q) > 9 and q[1] == 'spin_per_us':
                for k, x in zip(q[3::2], q[4::2]): c[k].append(int(x))
            if q[:2] == ['META', 'chip']: rev.add(q[4])
            if q[:2] == ['META', 'flash_id']: ids.add(q[2])
    fs = f'the C lines of all logs of the {n}'
    r = rev.pop() if len(rev) == 1 else sorted(rev); put('Table 2', e + '_REV', 'chip revision, ' + n, f'{int(r) // 100}.{int(r) % 100}' if isinstance(r, str) else r, fs.replace('C lines', 'META lines'))
    put('Table 2', e + '_ID', 'JEDEC id of the flash chip, ' + n, ' '.join(sorted(ids)), fs.replace('C lines', 'META lines'))
    for k, s, w in (('pend', 'PEND', 'control job'), ('mlp', 'MLP', 'classifier'), ('cnn_flash', 'CNNF', 'CNN with weights in flash'), ('cnn_ram', 'CNNR', 'CNN with weights in RAM')):
        put('Table 2', f'{e}_C_{s}', f'longest execution time of the {w} without flash work, µs, {n}', th(max(c[k])), fs)

# ---------------------------------------------------------------- Table 3 and Section 6: single operations
OPS = {('read', 4096): 'Read 4 KB (600)', ('write', 256): 'Write 256 B (600)', ('write', 4096): 'Write 4 KB (600)', ('erase', 4096): 'Erase 4 KB sector with data (600)', ('erase_blank', 4096): 'Erase 4 KB sector, blank (300)',
       ('block', 65536): 'Erase 64 KB block with data (96)', ('nvs', 4): 'Save a 4-byte setting (NVS) (1,200)', ('lfs', 256): 'Append 256 B to a file (LittleFS) (600)'}
SG = {}; rs = []; ws = []; lf = []
for b, e, n in BOARDS:
    F = [f'v30/{b}_single{x}.csv' for x in ('', '_r2', '_r3')]; g = collections.defaultdict(list)
    for q in rec(F, 'E'): g[(q[1], int(q[2]))].append(int(q[6]))
    SG[b] = g
    for k, name in OPS.items():
        assert int(re.search(r'\(([\d,]+)\)$', name)[1].replace(',', '')) == len(g[k]), (name, len(g[k]))
        put('Table 3', f'T3|{name}|{n} median', f'{name}: longest stall per call, median, ms, {n}', two(st.median(g[k]) / 1000), F); put('Table 3', f'T3|{name}|{n} maximum', f'{name}: longest stall per call, maximum, ms, {n}', two(max(g[k]) / 1000), F)
    er, bl = st.median(g[('erase', 4096)]), st.median(g[('block', 65536)])
    put('Section 1', e + '_ERASE_MED', 'median stall of a sector erase, ms, ' + n, f'{er / 1000:.1f}', F)
    put('Section 6', e + '_BLANK', 'erase of a blank sector, ms, ' + n, two(st.median(g[('erase_blank', 4096)]) / 1000), F)
    put('Section 6', e + '_BLOCK_GAIN', 'sixteen sector erases over one block erase, ' + n, f'{16 * er / bl:.1f}', F)
    put('Section 6', e + '_NVS_LONG', 'share of saved settings that erased a page, %, ' + n, f"{100 * np.mean([x > 1000 for x in g[('nvs', 4)]]):.1f}", F)
    lf += g[('lfs', 256)]
    rs += [max(v) - st.median(v) for k, v in g.items() if k[0] == 'read']; ws += [100 * (max(v) / st.median(v) - 1) for k, v in g.items() if k[0] == 'write' and k[1] >= 256]
F = [f'v30/{b}_single{x}.csv' for b in ('s3', 'esp32') for x in ('', '_r2', '_r3')]
put('Section 6', 'LFS_LONG', 'share of appends to a file that erased a sector, %', f'{100 * np.mean([x > 10000 for x in lf]):.0f}', F)
put('Section 6', 'RD_SPREAD', 'longest read minus the median, µs', f'{max(rs):.0f}', F); put('Section 6', 'WR_SPREAD', 'longest write of a page or more above the median, %', f'{max(ws):.1f}', F)

# ---------------------------------------------------------------- Section 6: slices (Fig. 2)
nsl = nei = 0
for b, e, n in BOARDS:
    F = [f'v30/{b}_slices.csv', f'v30/{b}_slices_r2.csv']; L = [(int(q[1]), int(q[4]), int(q[5]), int(q[8]), q[10] == '0', q[11] == '1') for q in rec(F, 'L')]
    N = [q for q in rec(f'v30/{b}_short.csv', 'N')]; Nf = [q for q in N if q[5] == '1']; U = [q for q in rec(f'v50/{b}_bslices.csv', 'U')]
    base = st.median(x[2] for x in L if x[0] == 40000); sl = [x for x in L if x[0] != 40000]; us = [q for q in U if q[1] != '0']
    assert all(x[4] and x[5] for x in sl) and all(q[9] == '0' and q[10] == '1' for q in us) and all(q[10] == '0' for q in Nf)
    nsl += len(sl) + len(us) + len(Nf); nei += len(sl) + len(us)
    F = F + [f'v30/{b}_short.csv']; W = [(x[0], x[1], x[2]) for x in L] + [(int(q[1]), int(q[4]), int(q[6])) for q in Nf]      # slice length, number of slices, working time of the chip
    p = np.polyfit([x[1] for x in W if x[0] >= 200], [x[2] for x in W if x[0] >= 200], 1); NOTE.append(f'{n}: straight-line fit for slices of at least 200 µs: {p[0]:.1f} µs per slice')
    put('Section 6', e + '_LOSS', 'erase time lost per slice of at least 200 µs, µs, rounded to tens, ' + n, f'{round(p[0], -1):.0f}', F)
    put('Section 6', e + '_EXTRA300', 'extra working time of a 4 KB erase in slices of 300 µs, %, ' + n, f'{100 * (st.median(x[2] for x in W if x[0] == 300) / base - 1):.0f}', F)
    b0 = st.median(int(q[6]) for q in U if q[1] == '0'); put('Section 6', e + '_BEXTRA300', 'extra working time of a 64 KB erase in slices of 300 µs, %, ' + n, f"{100 * (st.median(int(q[5]) for q in us if q[1] == '300') / b0 - 1):.0f}", f'v50/{b}_bslices.csv')
    su = [x[3] for x in sl]; put('Section 6', e + '_SUS', 'time until a suspend command takes effect, median, µs, ' + n, f'{st.median(su):.0f}', F); put('Section 6', e + '_SUSMAX', 'the same, longest, µs, ' + n, max(su), F)
    uf = [q for q in N if q[5] != '1']
    if uf: put('Section 6', e + '_UNFIN', 'slices after which an erase had not finished, and their length in µs, ' + n, ' '.join(sorted({f'{q[4]} at {q[1]}' for q in uf})), f'v30/{b}_short.csv')
FS = ['v30/*_slices*.csv', 'v30/*_short.csv', 'v50/*_bslices.csv']
put('Section 6', 'N_SLICED', 'sliced erases that left a blank area (all of them)', th(nsl), FS); put('Section 6', 'N_NEIGH', 'sliced erases with unchanged neighbours (all that were compared)', th(nei), FS)
for b, e, n, f in (('s3', 'S3', 'ESP32-S3', 'v30/s3_miss.csv'), ('esp32', 'E32', 'ESP32', 'v50/esp32_miss.csv')):
    g = collections.defaultdict(list)
    for q in rec(f, 'M'): g[q[1]].append(int(q[5]) / 1e6)
    NOTE.append(f'{n}: longest read during {[(k, len(v)) for k, v in g.items()]}')
    ks = [k for k in g if 'slic' in k or 'gate' in k]; ke = [k for k in g if k.startswith('erase') and k not in ks]
    put('Section 6', e + '_WAIT', 'longest wait of a read during an erase in one piece, median, ms, ' + n, f'{st.median(g[ke[0]]):.1f}', f); put('Section 6', e + '_WAITS', 'the same with slices of 300 µs, ms, ' + n, f'{st.median(g[ks[0]]):.2f}', f)

# ---------------------------------------------------------------- Section 6: early and late starts (Fig. 3)
for b, e, n in BOARDS: put('Section 6', e + '_EARLY', 'earliest start of a job before its release, µs, ' + n, -min(int(q[3]) for q in rec(f'v40/{b}_early.csv', 'Y')), f'v40/{b}_early.csv')
X = {b: rec(f'v50/{b}_late10k.csv', 'X') for b in ('s3', 'esp32')}; l0 = {b: [int(q[5]) for q in X[b] if q[1] == '0'] for b in X}; l1 = {b: [int(q[5]) for q in X[b] if q[1] == '1'] for b in X}
put('Section 6', 'LATE_N', 'stalls per series without the interrupt to core 1', th(len(l0['s3'])), 'v50/s3_late10k.csv'); put('Section 6', 'S3_LATE0', 'jobs that started late without the interrupt, ESP32-S3', sum(x > 60 for x in l0['s3']), 'v50/s3_late10k.csv')
put('Section 6', 'E32_LATE0', 'jobs that started late without the interrupt, ESP32', sum(x > 60 for x in l0['esp32']), 'v50/esp32_late10k.csv'); put('Section 6', 'LATE0_MAX', 'start of this job after the end of the stall, µs', max(l0['s3']), 'v50/s3_late10k.csv')
put('Section 6', 'LATE1_MAX', 'latest start with the interrupt, both boards, µs', max(max(v) for v in l1.values()), ['v50/s3_late10k.csv', 'v50/esp32_late10k.csv'])
y = [(q[2], q[5]) for q in rec('v50/s3_late.csv', 'X') if q[1] == '0' and int(q[5]) > 60]; z = [(q[2], q[5]) for q in X['s3'] if q[1] == '0' and int(q[5]) > 60]
put('Section 6', 'LATE_SAME', 'a shorter run with the same stalls hit the same job', 'yes' if y and y[0][0] == z[0][0] else 'no', ['v50/s3_late.csv', 'v50/s3_late10k.csv'])

# ---------------------------------------------------------------- Section 6: restarts and resets
K4 = {'s3': 'v30/s3_crash.csv', 'esp32': 'v50/esp32_crash.csv'}; K64 = {b: f'v50/{b}_crashb.csv' for b in ('s3', 'esp32')}
k4 = {b: rec(f, 'K') for b, f in K4.items()}; k64 = {b: rec(f, 'K') for b, f in K64.items()}; allk = [q for d in (k4, k64) for v in d.values() for q in v]
put('Section 6', 'N_CRASH4', 'restarts by software during a suspended 4 KB erase', sum(map(len, k4.values())), list(K4.values())); put('Section 6', 'N_CRASH64', 'the same with 64 KB erases', sum(map(len, k64.values())), list(K64.values()))
put('Section 6', 'CRASH_OK', 'areas blank and neighbours unchanged after these restarts', sum(q[9] == '0' and q[10] == '1' for q in allk), list(K4.values()) + list(K64.values()))
put('Section 6', 'N_CRASHE', 'ESP32: restarts after which the suspend bit was still set', sum(int(q[7]) & 0x80 > 0 for q in k4['esp32'] + k64['esp32']), ['v50/esp32_crash.csv', 'v50/esp32_crashb.csv'])
put('Section 6', 'N_CRASHS', 'ESP32-S3: restarts after which the suspend bit was still set', sum(int(q[7]) & 0x80 > 0 for q in k4['s3'] + k64['s3']), ['v30/s3_crash.csv', 'v50/s3_crashb.csv'])
def resets(rel):
    B, L, RS = collections.defaultdict(list), collections.defaultdict(list), []
    for q in raw(rel):
        if q[0] == 'B': B[int(q[1])].append(q[3:])          # lines after the restart
        elif q[0] == 'C': L[int(q[1])].append(q[3:])        # lines before the reset
        elif q[0] == 'D': L[int(q[1])].append(q[2:])        # last lines before the reset
        elif q[0] == 'R': RS.append(int(q[1]))
    return B, L, RS
o = collections.Counter(); HF = [f'v60/{b}_sus{k}.csv' for b in ('s3', 'esp32') for k in (4, 64)]
for f in HF:
    B, L, RS = resets(f); n = 16 if '64' in f else 1
    for k in RS:
        ar = [q for q in B[k + 1] if q[:2] == ['N', 'area']][0]; bt = [q for q in B[k + 1] if q[:2] == ['N', 'boot']][0]
        o['n'] += 1; o['bit'] += int(bt[7]) & 0x80 > 0; o['part'] += not (int(ar[3]) == n and int(ar[9]) == n)
put('Section 6', 'HS_N', 'resets by the reset line during a suspended erase', o['n'], HF); put('Section 6', 'HS_BIT', 'suspend bit set after them', o['bit'], HF); put('Section 6', 'HS_PART', 'area not completely blank after them', o['part'], HF)
HR = [f'v60/{b}_hard_{k}.csv' for b in ('s3', 'esp32') for k in ('a', 'mix', 'blk')]; HN = [f'v60/{b}_hard_native.csv' for b in ('s3', 'esp32')]
def hard(files):
    o = collections.Counter()
    for f in files:
        B, L, RS = resets(f); D = collections.defaultdict(list); block = 'blk' in f
        for q in raw(f):
            if q[0] == 'D': D[int(q[1])].append(q[2:])
        for k in RS:
            nb = B[k + 1]; o['n'] += 1; o['started'] += any(q[0] == 'READY' for q in nb); o['fs'] += not any('did not mount' in ','.join(q) for q in nb)
            fl = [q for q in nb if q[:2] == ['N', 'file']][0]; fl = dict(zip(fl[2::2], fl[3::2])); nv = int([q for q in nb if q[:2] == ['N', 'nvs']][0][3])
            V = [q for q in D.get(k, []) if q[0] == 'V']
            if V: o['v'] += 1; c, rn = int(V[-1][1]), int(V[-1][2]); o['lost'] += nv < c or (int(fl['last']) < rn and int(fl['records']) > 0) or int(fl['records']) == 0
            ar = [q for q in nb if q[:2] == ['N', 'area']][0]; dam, a, z = int(ar[3]), int(ar[5]), int(ar[7])
            if dam:
                w = [q for q in L[k] if q[0] in 'SWD' and len(q) > 1 and q[1].isdigit()]
                if not w: o['unknown'] += 1; continue
                s = int(w[-1][1]); cur = (s + 1) % 256 if w[-1][0] == 'D' else s
                ok = (cur // 16 * 16 <= a and z <= cur // 16 * 16 + 15) if block else (a == z and a in (cur, (cur + 1) % 256)); o['outside'] += not ok
    return o
h, hn = hard(HR), hard(HN)
put('Section 6', 'HR_ALL', 'resets at random moments with FlashGate', th(h['n']), HR); put('Section 6', 'HR_START', 'the board started and the file system could be opened', th(min(h['started'], h['fs'])), HR); put('Section 6', 'HR_OUT', 'resets with damage outside the sector or block in work', h['outside'], HR)
put('Section 6', 'HR_V', 'resets with a confirmation among the last lines', h['v'], HR); put('Section 6', 'HR_LOST', 'confirmed settings or records missing after them', h['lost'], HR); put('Section 6', 'HR_NAT', 'resets with the unchanged driver', hn['n'], HN); put('Section 6', 'HR_NLOST', 'confirmed settings or records missing after them', hn['lost'], HN)

# ---------------------------------------------------------------- Section 6: cost of the gate and wear
gc = []; jd = []
for b, e, n in BOARDS:
    Q = rec(f'v30/{b}_cost.csv', 'Q'); f = f'v30/{b}_cost.csv'; put('Section 6', e + '_SLACK1', 'slack test with one task, µs, ' + n, f'{int(Q[0][2]) / 240:.1f}', f); put('Section 6', e + '_SLACK6', 'slack test with six tasks, µs, ' + n, f'{int(Q[-1][2]) / 240:.1f}', f)
    gc += [int(q[4]) / 240 for q in Q]; jd += [int(q[3]) / 240 for q in Q]
put('Section 6', 'JOBDONE', 'call at the end of a job, µs', ' '.join(sorted({f'{x:.1f}' for x in jd})), ['v30/s3_cost.csv', 'v30/esp32_cost.csv']); put('Section 6', 'GATE_MIN', 'complete pass through the gate, shortest, µs', f'{min(gc):.0f}', ['v30/s3_cost.csv', 'v30/esp32_cost.csv']); put('Section 6', 'GATE_MAX', 'complete pass through the gate, longest, µs', f'{max(gc):.0f}', ['v30/s3_cost.csv', 'v30/esp32_cost.csv'])
for b, e, n in BOARDS:
    f = f'v50/{b}_wear2.csv'; V = rec(f, 'V'); assert sum(int(q[7]) for q in V) == 0
    for s, k, w in (('0', 'N', 'erased in one piece'), ('1', 'C', 'erased in slices')):
        a = st.median(int(q[4]) for q in V if q[2] == s and int(q[3]) <= 100) / 1000; z = st.median(int(q[4]) for q in V if q[2] == s and int(q[3]) > 2500) / 1000
        put('Section 6', f'W_{e}_{k}0', f'sectors {w}: median erase time in the first 100 cycles, ms, {n}', f'{a:.1f}', f); put('Section 6', f'W_{e}_{k}1', f'sectors {w}: median erase time in the last 500 cycles, ms, {n}', f'{z:.1f}', f); put('Section 6', f'W_{e}_{k}P', f'sectors {w}: growth, %, {n}', f'{100 * (z / a - 1):.0f}', f)
put('Section 6', 'WEAR_N', 'erase cycles per sector', th(max(int(q[3]) for q in V)), ['v50/s3_wear2.csv', 'v50/esp32_wear2.csv'])

# ---------------------------------------------------------------- Tables 4 and 5: application set
MODE = {'Native': 'native', 'Idle': 'idle', 'Whole': 'whole', 'Fixed': 'fixed', 'Gap': 'gap', 'Server': 'server', 'Tolerance': 'tolerance', 'FlashGate': 'sliced', 'Hardware suspend': 'hwsuspend'}
AF = {b: [f'v70/{b}_main_app{k}.csv' for k in (1, 2, 3)] for b in ('s3', 'esp32')}; APP = {b: bycond(AF[b]) for b in AF}; HWF = ['v70/s3_hw_app_new_INCOMPLETE.csv', 'v70/s3_hw_app_new2_INCOMPLETE.csv', 'v70/s3_hw_blk_new.csv']; HWA = bycond(HWF)
LOADS = (('nvs', 'settings'), ('log', 'log'), ('upd', 'update'), ('updblk', 'block upd.'), ('upd+log+nvs', 'mix'))
def ctl(D, mode, load, exp='app'):
    v = [d for d in D if d['mode'] == mode and d['load'] == load and (exp is None or d['exp'] == exp)]
    if not v: return None
    p = [t for d in v for t in d['tasks'] if t[6] == 'P']
    return dict(n=len(v), nm=sum(int(t[12]) for t in p), miss=100 * sum(int(t[12]) for t in p) / sum(int(t[11]) for t in p), kb=float(np.mean([d['kb'] for d in v])), worst=max(int(t[14]) for t in p) / 1000)
C = {}
for name, m in MODE.items():
    for b, e, n in BOARDS:
        P = 'S3' if b == 's3' else 'ESP32'; D, ex = (HWA, None) if m == 'hwsuspend' else (APP[b], 'app'); F = HWF if m == 'hwsuspend' else AF[b]
        for l, ln in LOADS:
            c = None if m == 'hwsuspend' and b == 'esp32' else ctl(D, m, l, ex); C[(b, m, l)] = c
            put('Table 4', f'T4|{name}|{P} {ln}', f'{name}, load {ln}: control jobs missed, %, {n}', '–' if c is None else '0' if c['nm'] == 0 else f"{c['miss']:.1f}", F)
        for l, ln in (('upd', 'update'), ('updblk', 'block upd.'), ('upd+log+nvs', 'mix')):
            c = C[(b, m, l)]; put('Table 5', f'T5|{name}|{P} {ln}', f'{name}, load {ln}: update speed, KB/s, {n}', '–' if c is None else f"{c['kb']:.0f}", F)
        c = C[(b, m, 'upd')]; put('Table 5', f'T5|{name}|{P} response', f'{name}: longest response time of a control job during the update, ms, {n}', '–' if c is None else f"{c['worst']:.0f}" if c['worst'] >= 10 else f"{c['worst']:.2f}", F)
AA = AF['s3'] + AF['esp32']; hv = [C[(b, 'native', l)]['miss'] for b in AF for l in ('upd', 'updblk', 'upd+log+nvs')]
put('Section 7', 'NAT_MIN', 'unchanged driver under the three heavy loads: control jobs missed, lowest, %', f'{min(hv):.0f}', AA); put('Section 7', 'NAT_MAX', 'the same, highest, %', f'{max(hv):.0f}', AA); put('Abstract', 'WORST_NATIVE', 'unchanged driver, largest share of missed control jobs, %', f'{max(hv):.0f}', AA)
sh = []; cache = 0; gr = 0
for b, e, n in BOARDS:
    D = APP[b]; F = AF[b]; nat = C[(b, 'native', 'upd')]; fg = C[(b, 'sliced', 'upd')]; put('Section 1', e + '_APP_NAT_UPD', 'control jobs missed during an update with the unchanged driver, %, ' + n, f"{nat['miss']:.0f}", F); put('Section 7', 'NAT_LOG_' + e, 'control jobs missed with the load log, unchanged driver, %, ' + n, f"{C[(b, 'native', 'log')]['miss']:.1f}", F)
    put('Abstract', 'REL_' + e, 'update speed of FlashGate relative to the unchanged driver, %, ' + n, f"{100 * fg['kb'] / nat['kb']:.0f}", F); sh += [100 * C[(b, m, 'upd')]['kb'] / nat['kb'] for m in ('gap', 'server', 'tolerance', 'sliced')]
    put('Section 7', e + '_BLK_FG', 'block update with FlashGate, KB/s, ' + n, f"{C[(b, 'sliced', 'updblk')]['kb']:.0f}", F); put('Section 7', e + '_BLK_SEC', 'block update with FlashGate, erased sector by sector, KB/s, ' + n, f"{ctl(D, 'sliced', 'updblk', 'blksec')['kb']:.0f}", F); put('Section 7', e + '_UPD_NAT', 'update with the unchanged driver, KB/s, ' + n, f"{nat['kb']:.0f}", F)
    long_ = lambda kind, mode, loads=None: max(int(t[14]) for d in D if d['mode'] == mode and d['exp'] == 'app' and (loads is None or d['load'] in loads) for t in d['tasks'] if t[6] == kind) / 1000
    gr = max(gr, long_('P', 'gap')); cache = max(cache, 100 * (long_('F', 'gap') / long_('F', 'native', ('none',)) - 1)); put('Section 7', 'CNN_FG_' + e, 'longest response time of the CNN with FlashGate, ms, ' + n, f"{long_('F', 'sliced'):.0f}", F); put('Section 7', 'CNN_TOL_' + e, 'the same with Tolerance, ms, ' + n, f"{math.ceil(long_('F', 'tolerance') - .5):.0f}", F)
    put('Section 7', 'APP_OK_' + e, 'jobs of all three tasks missed with Whole, Fixed, Gap, Server, Tolerance or FlashGate, ' + n, sum(d['missed'] for d in D if d['mode'] in ('whole', 'fixed', 'gap', 'server', 'tolerance', 'sliced')), F)
put('Section 7', 'APP_SAFE_RANGE', 'speed of Gap, Server, Tolerance and FlashGate relative to the unchanged driver', f'{min(sh):.0f} to {max(sh):.0f}%', AA); put('Section 7', 'GAP_RESP', 'longest response time of a control job with Gap, ms', f'{gr:.2f}', AA); put('Section 7', 'CACHE', 'growth of the longest response time of the CNN with Gap, at most %', f'{math.ceil(cache * 10) / 10:.1f}', AA)
SF = ['v50/s3_soak.csv', 'v50/esp32_soak.csv']; so = bycond(SF); put('Section 7', 'SOAK_JOBS', 'jobs in the runs of two hours, none missed', th(sum(d['jobs'] for d in so)) if sum(d['missed'] for d in so) == 0 else 'missed', SF); put('Section 7', 'SOAK_MB', 'data written in these runs, MB', f"{sum(d['written'] for d in so) / 1e6:.0f}", SF)

# ---------------------------------------------------------------- Table 6: random sets
RF = {b: [f'v70/{b}_main_r{k}.csv' for k in (1, 2, 3, 4)] for b in ('s3', 'esp32')}; R2 = {b: bycond(RF[b]) for b in RF}; DF = {b: f'v70/{b}_main_d.csv' for b in RF}; RD = {b: bycond(DF[b]) for b in RF}
WF = {b: ['v50/' + f for f in sorted(os.listdir(R + '/v50')) if f.startswith(b + '_random_')] for b in RF}; WH = {b: [d for d in bycond(WF[b]) if d['mode'] == 'whole'] for b in RF}; HRD = bycond('v70/s3_hw_rand2.csv')
def row6(D, mode, pat):
    v = [d for d in D if d['mode'] == mode and re.match(pat, d['exp'])]
    if not v: return None
    return dict(n=len({d['exp'] for d in v}), bad=len({d['exp'] for d in v if d['missed']}), pct=100 * sum(d['missed'] for d in v) / sum(d['jobs'] for d in v), missed=sum(d['missed'] for d in v), kb=med([d['kb'] for d in v]), stuck=sum(d['kb'] == 0 for d in v))
for name, m in MODE.items():
    for b, e, n in BOARDS:
        P = 'S3' if b == 's3' else 'ESP32'; c = (row6(HRD, m, r'^rand\d+$') if b == 's3' else None) if m == 'hwsuspend' else row6(WH[b], m, r'^rand\d+$') if m == 'whole' else row6(R2[b], m, r'^rand\d+$'); F = 'v70/s3_hw_rand2.csv' if m == 'hwsuspend' else WF[b] if m == 'whole' else RF[b]
        if c: assert c['n'] == (100 if m == 'hwsuspend' else 200), (name, b, c['n'])
        for col, w, x in (('sets with miss', 'sets with a missed job', lambda c: c['bad']), ('jobs missed (%)', 'jobs missed, %', lambda c: '0' if c['missed'] == 0 else f"{c['pct']:.1f}"), ('median KB/s', 'median update speed, KB/s', lambda c: f"{c['kb']:.0f}"), ('no update', 'sets without progress', lambda c: c['stuck'])):
            put('Table 6', f'T6|{name}|{P} {col}', f'{name}, random sets: {w}, {n}', '–' if c is None else x(c), F)
        c = row6(RD[b], m, r'^rdl\d+$'); put('Table 6', f'T6|{name}|{P} miss, shorter', f'{name}, 50 sets with shorter deadlines: sets with a missed job, {n}', '–' if c is None else c['bad'], DF[b])
def ratio(D, a, c, pat, E=None):
    A = {d['exp']: d['kb'] for d in D if d['mode'] == a and re.match(pat, d['exp'])}; B = {d['exp']: d['kb'] for d in (E or D) if d['mode'] == c and re.match(pat, d['exp'])}
    return med([A[k] / B[k] for k in A if B.get(k, 0) > 0 and A[k] > 0])
Tm = lambda d: min(int(t[7]) for t in d['tasks'])
for b, e, n in BOARDS:
    put('Section 7', 'FIX_BAD_' + e, 'random sets that lost jobs with Fixed, ' + n, row6(R2[b], 'fixed', r'^rand')['bad'], RF[b])
    for k, m, w in (('FG_SRV_', 'server', 'Server'), ('FG_GAP_', 'gap', 'Gap'), ('FG_TOL_', 'tolerance', 'Tolerance')): put('Section 7', k + e, f'speed of FlashGate over {w}, median of the random sets, {n}', f"{ratio(R2[b], 'sliced', m, r'^rand'):.2f}", RF[b])
    put('Section 7', 'FGD_SRV_' + e, 'speed of FlashGate over Server with shorter deadlines, median, ' + n, f"{ratio(RD[b], 'sliced', 'server', r'^rdl'):.2f}", DF[b])
    for P in (1, 2, 3):
        D = [d for d in RD[b] if d['exp'].startswith('rst') and Tm(d) == P * 1000]; assert sum(d['missed'] for d in D if d['mode'] in ('gap', 'server', 'tolerance', 'sliced')) == 0
        put('Section 7', f'RT{P}_{e}', f'speed of FlashGate over Gap, shortest period {P} ms, median, {n}', f"{ratio(D, 'sliced', 'gap', r'^rst'):.2f}", DF[b])
AP = [d for b in RF for d in R2[b] + RD[b]]; F = RF['s3'] + RF['esp32'] + list(DF.values())
for k, m in (('Z_SRV', 'server'), ('Z_TOL', 'tolerance'), ('Z_GAP', 'gap'), ('Z_FG', 'sliced')): put('Section 7', k, f'runs with periodic random sets without progress, {m}', sum(d['kb'] == 0 for d in AP if d['mode'] == m), F)
put('Section 7', 'Z_N', 'runs with periodic random sets per method, both boards', sum(d['mode'] == 'sliced' for d in AP), F)
put('Section 7', 'RAND_OK', 'jobs missed in the periodic random sets with Gap, Server, Tolerance or FlashGate', sum(d['missed'] for d in AP if d['mode'] in ('gap', 'server', 'tolerance', 'sliced')), F)

# ---------------------------------------------------------------- Table 7: sporadic tasks
SP = {b: bycond(f'v70/{b}_spor.csv') for b in RF}; SA = {b: bycond(f'v70/{b}_sporapp.csv') for b in RF}; TO = {b: bycond(f'v70/{b}_tol.csv') for b in RF}
for name in ('Native', 'Gap', 'Server', 'Tolerance', 'FlashGate'):
    m = MODE[name]
    for b, e, n in BOARDS:
        P = 'S3' if b == 's3' else 'ESP32'; tol = m == 'tolerance'; D = [d for d in (TO if tol else SP)[b] if d['mode'] == m and re.match(r'^spo\d+$', d['exp'])]; A = [d for d in (TO if tol else SA)[b] if d['mode'] == m and d['exp'] == 'spoapp' and d['load'] == 'upd']; F1 = f'v70/{b}_tol.csv' if tol else f'v70/{b}_spor.csv'; F2 = f'v70/{b}_tol.csv' if tol else f'v70/{b}_sporapp.csv'
        assert len(D) == 100 and (m == 'native' or sum(d['missed'] for d in D + A) == 0)
        put('Table 7', f'T7|{name}|{P} sets with miss', f'{name}, sporadic sets: sets with a missed job, {n}', sum(d['missed'] > 0 for d in D), F1); put('Table 7', f'T7|{name}|{P} median KB/s', f'{name}, sporadic sets: median update speed, KB/s, {n}', f"{med([d['kb'] for d in D]):.0f}", F1)
        put('Table 7', f'T7|{name}|{P} no update', f'{name}, sporadic sets: sets without progress, {n}', sum(d['kb'] == 0 for d in D), F1); put('Table 7', f'T7|{name}|{P} appl. set KB/s', f'{name}, application set with both networks on demand: update speed, KB/s, {n}', f"{np.mean([d['kb'] for d in A]):.0f}", F2)
SPO = r'^spo\d'
for b, e, n in BOARDS:
    f = f'v70/{b}_spor.csv'; put('Section 7', 'SP_G_' + e, 'speed of FlashGate over Gap, sporadic sets, median, ' + n, f"{ratio(SP[b], 'sliced', 'gap', SPO):.1f}", f); put('Section 7', 'SP_S_' + e, 'speed of FlashGate over Server, sporadic sets, median, ' + n, f"{ratio(SP[b], 'sliced', 'server', SPO):.2f}", f)
    put('Section 7', 'SP_T_' + e, 'speed of FlashGate over Tolerance, sporadic sets, median, ' + n, f"{ratio(SP[b], 'sliced', 'tolerance', SPO, TO[b]):.2f}", [f, f'v70/{b}_tol.csv'])
m = {d['cond']: d['exp'] for d in SP['s3']}; sp = {m[int(q[1])]: [int(x) for x in q[2:]] for q in rec('v70/s3_spor.csv', 'SPOR')}; put('Section 7', 'SP_SHARE', 'share of sporadic tasks in these sets, %', f"{100 * sum(map(sum, sp.values())) / sum(map(len, sp.values())):.0f}", 'v70/s3_spor.csv')

# ---------------------------------------------------------------- Fig. 5: deadline of the control job; Fig. 6: pendulum
KN = {}
for b, e, n in BOARDS:
    D = [d for d in bycond(f'v70/{b}_dl2.csv') if d['mode'] == 'sliced']; assert sum(d['missed'] for d in D) == 0
    KN[b] = sorted((int([t for t in d['tasks'] if t[6] == 'P'][0][8]), int([t for t in d['tasks'] if t[6] == 'P'][0][14]) / 1000, d['kb']) for d in D); s = '' if b == 's3' else '_E'
    put('Section 7', 'KNOB_VMIN' + s, 'Fig. 5: lowest update speed, KB/s, ' + n, f'{min(x[2] for x in KN[b]):.0f}', f'v70/{b}_dl2.csv'); put('Section 7', 'KNOB_VMAX' + s, 'Fig. 5: highest update speed, KB/s, ' + n, f'{max(x[2] for x in KN[b]):.0f}', f'v70/{b}_dl2.csv')
put('Section 7', 'KNOB_R5', 'Fig. 5: longest response time with a deadline of 5 ms, ms', f'{max(KN[b][-1][1] for b in KN):.2f}', ['v70/s3_dl2.csv', 'v70/esp32_dl2.csv']); put('Section 7', 'KNOB_R08', 'Fig. 5: longest response time with a deadline of 0.8 ms, ms', f'{max(KN[b][0][1] for b in KN):.2f}', ['v70/s3_dl2.csv', 'v70/esp32_dl2.csv'])
dev = 0; fall = collections.defaultdict(list)
for b in RF:
    A = collections.defaultdict(list)
    for k in (1, 2, 3):
        f = f'v50/{b}_ctrl_r{k}.csv'; ex = {q[1]: (q[2], q[3], q[4]) for q in raw(f) if q[0] == 'T'}
        for q in rec(f, 'P'): A[ex[q[1]]].append((float(q[5]), int(q[6])))
    base = {k[0]: [x[0] for x in v] for k, v in A.items() if k[2] == 'none'}; dev = max([dev] + [abs(x[0] - y) for k, v in A.items() if k[1] in ('gap', 'sliced') for x in v for y in base[k[0]]])
    for k, v in A.items():
        if any(x[1] for x in v): fall[(b, k[1], k[2])].append(int(k[0][4:])); NOTE.append(f'pendulum fell: {b} {k}: {[x[1] for x in v]} times in the three runs')
CF = [f'v50/{b}_ctrl_r{k}.csv' for b in RF for k in (1, 2, 3)]; put('Section 7', 'CTRL_DIFF', 'largest change of the angle with Gap or FlashGate, rad, rounded up', f'{math.ceil(dev * 1e4 - 1e-9) / 1e4:.4f}', CF)
put('Section 7', 'FALL_LEN', 'pendulums that fell with the unchanged driver and 64 KB erases, ESP32-S3', ' and '.join(map(str, sorted(fall[('s3', 'native', 'updblk')]))) + ' cm', CF[:3]); put('Section 7', 'FALL_E', 'the same on the ESP32', ' and '.join(map(str, sorted(set(fall[('esp32', 'native', 'updblk')] + fall[('esp32', 'idle', 'updblk')])))) + ' cm', CF[3:])
put('Section 7', 'FALL_G', 'falls with Gap or FlashGate', sum(len(v) for k, v in fall.items() if k[1] in ('gap', 'sliced')), CF)

# ---------------------------------------------------------------- wrong bounds
a9 = []
for b, e, n in BOARDS:
    F = [f'v50/{b}_sens_a.csv', f'v50/{b}_sens_b.csv']; g = collections.defaultdict(list)
    for d in bycond(F): g[int(re.match(r'sens(\d+)_', d['exp'])[1])].append(d)
    a9 += g[90]; put('Section 7', 'SENS_90_' + e, 'sets that lost jobs with 90% of the bound, ' + n, sum(d['missed'] > 0 for d in g[90]), F); put('Section 7', 'SENS_OK_' + e, 'jobs missed with the correct or a larger bound, ' + n, sum(d['missed'] for p in g if p >= 100 for d in g[p]), F)
    for p, k in ((100, 'V1'), (125, 'V125')): put('Section 7', f'SENS_{k}_{e}', f'median update speed with {p}% of the bound, KB/s, {n}', f"{med([d['kb'] for d in g[p]]):.0f}", F)
    for p, k in ((150, 'Z15'), (200, 'Z2')): put('Section 7', f'SENS_{k}_{e}', f'sets without progress with {p}% of the bound, {n}', sum(d['kb'] == 0 for d in g[p]), F)
    put('Section 7', 'SENS_N' + ('' if b == 's3' else '_E'), 'sets per bound, ' + n, len(g[100]), F)
put('Section 7', 'SENS_90P', 'jobs missed with 90% of the bound, %, both boards', f"{100 * sum(d['missed'] for d in a9) / sum(d['jobs'] for d in a9):.1f}", 'v50/*_sens_*.csv')

# ---------------------------------------------------------------- Theorem 2 on the boards
CHIP = {'s3': dict(J=600, page=60 + 343), 'esp32': dict(J=200, page=70 + 625)}; DEL, EPS, SUS = 100, 50, 100
def sigma(ts, i, J):
    """formula (5), tried at all jumps in a long range"""
    T, D, C_ = ts[i]; lim = D + 4 * max(t[0] for t in ts) + J; ys = [(D, False)]
    for Tj, Dj, Cj in ts[:i]: ys += [(k * Tj - J, True) for k in range(0, (lim + J) // Tj + 2) if D <= k * Tj - J <= lim]
    return min(y - C_ - sum(((y + J) // Tj + 1 if r else up(y + J, Tj)) * Cj for Tj, Dj, Cj in ts[:i]) for y, r in ys)
def X(ts, J, F):
    """formula (6): smallest solution of x = F + sum of ceil((x + J + D) / T) C"""
    if sum(c / T for T, D, c in ts) >= 0.99999: return None
    x = F + sum(c for T, D, c in ts)
    while True:
        y = F + sum(up(x + J + D, T) * c for T, D, c in ts)
        if y <= x: return x
        x = y
def requests(f):
    r = collections.defaultdict(list)
    for q in rec(f, 'RQ'): r[int(q[1])].append(tuple(map(int, q[2:6])))
    return r
def theorem2(b, files, want=lambda d: True):
    out = []; J, page = CHIP[b]['J'], CHIP[b]['page']
    for f in files:
        rq = requests(f); core = {int(q[1]): [int(x) for x in q[2:]] for q in rec(f, 'CORES')}
        for d in bycond(f):
            if d['mode'] != 'sliced' or not want(d): continue
            ts = [(int(t[7]), int(t[8]), int(t[10])) for t in d['tasks']]; m = re.match(r'smin(\d+)_', d['exp']); emin = max((int(m[1]) if m else 300) + SUS, page); k = core.get(d['cond'])
            if k: c1 = [a for a, x in zip(ts, k) if x == 1]; c0 = [a for a, x in zip(ts, k) if x == 0]; s = min(min(sigma(c0, i, J) for i in range(len(c0))), min(sigma(c1, i, J) - sum(x[2] for x in c1[:i + 1]) for i in range(len(c1)))); all_ = c1 + c0; wb = X(all_, J, EPS)
            else: s = min(sigma(ts, i, J) for i in range(len(ts))); all_ = ts; wb = X(ts, J, 0) + EPS
            o = dict(ok=DEL + EPS + emin <= s, wb=wb, wait=d['wait'], kb=d['kb'], missed=d['missed'], req=[]); st_ = None
            if o['ok'] and wb:
                for kind, t, mm, F in rq[d['cond']]:
                    if kind == 0: st_ = (t, mm, F)
                    elif st_: o['req'].append((t - st_[0]) / X(all_, J, F - st_[2] + (mm - st_[1]) * (DEL + EPS)))
            out.append(o)
    return out
P_, S2, W2 = {}, {}, {}
PF = {b: RF[b] + [DF[b], f'v70/{b}_main_min.csv'] for b in RF}
for b in RF: P_[b] = theorem2(b, PF[b], lambda d: not d['exp'].startswith('smin300_')); S2[b] = theorem2(b, [f'v70/{b}_spor.csv']); W2[b] = theorem2(b, [f'v70/{b}_two.csv'])
allr = [x for b in RF for x in P_[b] + S2[b]]; ok = [x for x in allr if x['ok']]; F = PF['s3'] + PF['esp32'] + ['v70/s3_spor.csv', 'v70/esp32_spor.csv']
ceil100 = lambda x: math.ceil(100 * x - 1e-9)
for b, e, n in BOARDS: put('Section 7', 'P_OK_' + e, 'runs with periodic sets that meet the condition of Theorem 2, ' + n, sum(x['ok'] for x in P_[b]), PF[b]); put('Section 7', 'SPC_' + e, 'sporadic sets that meet it, ' + n, sum(x['ok'] for x in S2[b]), f'v70/{b}_spor.csv')
put('Section 7', 'P_N', 'runs with periodic sets per board', len(P_['s3']), PF['s3']); put('Section 7', 'P_STUCK', 'runs without progress although the condition is met', sum(x['kb'] == 0 for x in ok), F); put('Section 7', 'P_Z', 'runs without progress, all violate the condition', sum(x['kb'] == 0 for x in allr), F)
put('Section 7', 'P_MAX', 'longest wait for a piece relative to its bound, at most %', ceil100(max(x['wait'] / x['wb'] for x in ok)), F); put('Section 7', 'RQ_MAX', 'longest request relative to its bound, at most %', ceil100(max(r for x in ok for r in x['req'])), F); put('Section 7', 'RQ_N', 'requests compared with their bound', th(sum(len(x['req']) for x in ok)), F)
F = ['v70/s3_two.csv', 'v70/esp32_two.csv']; fin = [x for b in RF for x in W2[b] if x['ok'] and x['wb']]
for b, e, n in BOARDS: put('Section 7', 'TWC_' + e, 'sets with tasks on both cores that meet the slack condition, ' + n, sum(x['ok'] for x in W2[b]), f'v70/{b}_two.csv'); put('Section 7', 'TWF_' + e, 'of these with a total utilization below 1, ' + n, sum(bool(x['ok'] and x['wb']) for x in W2[b]), f'v70/{b}_two.csv')
put('Section 7', 'TWR_MAX', 'both cores: longest wait or request relative to its bound, at most %', ceil100(max([x['wait'] / x['wb'] for x in fin] + [r for x in fin for r in x['req']])), F); put('Section 7', 'TWZ', 'both cores: runs without progress, all violate the condition', sum(x['kb'] == 0 for b in RF for x in W2[b]) if not any(x['kb'] == 0 and x['ok'] for b in RF for x in W2[b]) else 'error', F); put('Section 7', 'TW_ALL', 'sets with tasks on both cores', len(W2['s3']), F)
put('Section 7', 'TW_MISS', 'both cores: jobs missed in these runs', sum(x['missed'] for b in RF for x in W2[b]), F)
# bound for a firmware image: longest erase of Table 3, pieces of the shortest length, one page per write
IMG = {'s3': 1076704, 'esp32': 1089712}; LAT = {'s3': 28, 'esp32': 32}; LOSS = {'s3': 70, 'esp32': 50}
for b, e, n in BOARDS:
    d = [d for d in APP[b] if d['mode'] == 'sliced' and d['load'] == 'upd' and d['exp'] == 'app'][0]; ts = [(int(t[7]), int(t[8]), int(t[10])) for t in d['tasks']]; sec = up(IMG[b], 4096); ns = up(max(SG[b][('erase', 4096)]), 300 + LAT[b] - LOSS[b]); m = sec * (ns + 16)
    x = X(ts, CHIP[b]['J'], sec * (ns * 400 + 16 * CHIP[b]['page']) + m * (DEL + EPS)) / 1e6; NOTE.append(f'{n}: guaranteed time of an image of {IMG[b]} bytes {x:.2f} s ({sec} sectors, {ns} slices each)'); put('Section 7', 'GU_' + e, 'guaranteed time for erasing and writing a firmware image, s, rounded up, ' + n, math.ceil(x), [AF[b][0], f'v30/{b}_single*.csv'])
    put('Section 7', 'GM_' + e, 'time for the same image at the measured speed, s, ' + n, f"{IMG[b] / 1024 / C[(b, 'sliced', 'upd')]['kb']:.1f}", AF[b])

# ---------------------------------------------------------------- tasks on both cores
tj = 0; tn = {}
for b, e, n in BOARDS:
    f = f'v60/{b}_both.csv'; put('Section 7', 'BF_' + e, 'slowdown of a computing job when the other core computes as well, ' + n, f"{float(rec(f, 'C2')[0][8]):.1f}", f); co = {int(q[1]): [int(x) for x in q[2:]] for q in rec(f, 'CORES')}; D = bycond(f); a = collections.defaultdict(lambda: [0, 0, 0, 0]); kb = collections.defaultdict(list)
    for d in D:
        for t, k in zip(d['tasks'], co[d['cond']]): a[(d['mode'], d['load'])][2 * k] += int(t[12]); a[(d['mode'], d['load'])][2 * k + 1] += int(t[11])
        kb[(d['mode'], d['load'])].append(d['kb'])
    v = a[('native', 'upd')]; put('Section 7', 'BO_N1_' + e, 'both cores, application set, unchanged driver: jobs missed on core 1, %, ' + n, f'{100 * v[2] / v[3]:.1f}', f); put('Section 7', 'BO_N0_' + e, 'the same on core 0, %, ' + n, f'{100 * v[0] / v[1]:.1f}', f)
    put('Section 7', 'BO_G_' + e, 'both cores, application set: update speed with Gap, KB/s, ' + n, f"{np.mean(kb[('gap', 'upd')]):.0f}", f); put('Section 7', 'BO_F_' + e, 'the same with FlashGate, KB/s, ' + n, f"{np.mean(kb[('sliced', 'upd')]):.0f}", f); put('Section 7', 'BO_OK_' + e, 'jobs missed with Gap or FlashGate, ' + n, sum(d['missed'] for d in D if d['mode'] in ('gap', 'sliced')), f)
    f = f'v60/{b}_two.csv'; D = bycond(f); put('Section 7', 'TW_NAT_' + e, 'both cores, random sets that lost jobs with the unchanged driver, ' + n, sum(d['missed'] > 0 for d in D if d['mode'] == 'native'), f); assert sum(d['missed'] for d in D if d['mode'] != 'native') == 0
    tj += sum(d['jobs'] for d in D if d['mode'] != 'native'); put('Section 7', 'TW_G_' + e, 'both cores: speed of FlashGate over Gap, median, ' + n, f"{ratio(D, 'sliced', 'gap', r'^two'):.2f}", f); put('Section 7', 'TW_S_' + e, 'both cores: speed of FlashGate over Server, median, ' + n, f"{ratio(D, 'sliced', 'server', r'^two'):.1f}", f)
    z = {m: {d['exp'] for d in D if d['mode'] == m and d['kb'] == 0} for m in ('gap', 'server', 'sliced')}; tn[b] = z; put('Section 7', 'TWZ_' + e, 'both cores: sets without progress with Server, ' + n, len(z['server']), f); put('Section 7', 'TWZF_' + e, 'both cores: sets without progress with FlashGate but progress with Gap, ' + n, len(z['sliced'] - z['gap']), f)
put('Section 7', 'TW_JOBS', 'both cores: jobs of Gap, Server and FlashGate, none missed', th(tj), ['v60/s3_two.csv', 'v60/esp32_two.csv'])
F = [f'v60/two_wrong_bounds/{b}_two_INCOMPLETE.csv' for b in RF]; w = [d for d in bycond(F) if d['mode'] == 'sliced']; put('Section 7', 'WB_BAD', 'first series with bounds from an idle other core: sets that lost jobs with FlashGate', sum(d['missed'] > 0 for d in w), F); put('Section 7', 'WB_ALL', 'sets in this series', len(w), F)

# ---------------------------------------------------------------- Table 8: updates over Wi-Fi
OF = {'s3': 'v50/s3_ota2.csv', 'esp32': 'v50/esp32_ota4.csv'}; OT = {}
for b, e, n in BOARDS:
    D = bycond(OF[b]); O = {int(q[1]): q for q in rec(OF[b], 'O')}; P = 'S3' if b == 's3' else 'ESP32'
    for name in ('Native', 'Idle', 'Fixed', 'FlashGate'):
        v = [d for d in D if d['mode'] == MODE[name]]; p = [t for d in v for t in d['tasks'] if t[6] == 'P']; ms = np.mean([int(O[d['cond']][7]) for d in v]) / 1000; mi = 100 * sum(int(t[12]) for t in p) / sum(int(t[11]) for t in p); OT[(b, name)] = (ms, mi, sum(d['missed'] for d in v))
        put('Table 8', f'T8|{name}|{P} valid images', f'{name}: valid images, {n}', f"{sum(O[d['cond']][5] == '1' for d in v)} of {len(v)}", OF[b]); put('Table 8', f'T8|{name}|{P} mean time (s)', f'{name}: mean time of an update, s, {n}', f'{ms:.1f}', OF[b]); put('Table 8', f'T8|{name}|{P} control jobs missed (%)', f'{name}: control jobs missed, %, {n}', '0' if mi == 0 else f'{mi:.1f}', OF[b])
    put('Section 7', 'OTA_NAT_' + e, 'updates over Wi-Fi, unchanged driver: control jobs missed, %, ' + n, f"{OT[(b, 'Native')][1]:.0f}", OF[b]); put('Section 7', 'OTA_REL_' + e, 'updates over Wi-Fi: time with FlashGate over the unchanged driver, ' + n, f"{OT[(b, 'FlashGate')][0] / OT[(b, 'Native')][0]:.2f}", OF[b]); put('Section 7', 'OTA_OK_' + e, 'updates over Wi-Fi: jobs of all tasks missed with FlashGate, ' + n, OT[(b, 'FlashGate')][2], OF[b])
F = ['v50/s3_ota.csv', 'v50/esp32_ota.csv']; d1 = [d for d in bycond(F) if d['mode'] == 'sliced']; lt = [(t[6], int(t[12]), int(t[14]) - int(t[8])) for d in d1 for t in d['tasks'] if int(t[12])]
put('Section 7', 'OTA100', 'first series with 100 µs: jobs missed and run', f"{sum(d['missed'] for d in d1)} of {th(sum(d['jobs'] for d in d1))}", F); put('Section 7', 'OTA100_L', 'late by at most, µs', max(x[2] for x in lt), F); put('Section 7', 'OTA100_K', 'kind of the late jobs (P = control job)', ' '.join(sorted({x[0] for x in lt})), F)

# ---------------------------------------------------------------- options of the SDK, interrupt test
cn = [t for d in HWA if d['load'] == 'upd' for t in d['tasks'] if t[6] == 'F']; c0 = [t for d in APP['s3'] if d['mode'] == 'native' and d['load'] == 'none' and d['exp'] == 'app' for t in d['tasks'] if t[6] == 'F']; c0 = c0 or [t for d in HWA if d['load'] == 'none' for t in d['tasks'] if t[6] == 'F']
put('Section 7', 'HW_CNNM', 'hardware suspend: deadlines of the CNN missed during the update', sum(int(t[12]) for t in cn), HWF); put('Section 7', 'HW_CNNN', 'jobs of the CNN in these runs', sum(int(t[11]) for t in cn), HWF); put('Section 7', 'HW_CNN0', 'mean response time of the CNN without flash work, ms', f'{np.mean([int(t[15]) for t in c0]) / 1000:.0f}', HWF); put('Section 7', 'HW_CNN1', 'the same during the update with hardware suspend, ms', th(round(np.mean([int(t[15]) for t in cn]) / 1000)), HWF)
put('Section 7', 'HW_OTHER', 'hardware suspend: jobs of the control loop and the classifier missed', sum(int(t[12]) for d in HWA for t in d['tasks'] if t[6] in 'PM'), HWF); put('Section 7', 'HW_V_APP', 'hardware suspend: update speed in the application set, KB/s', f"{C[('s3', 'hwsuspend', 'upd')]['kb']:.0f}", HWF); put('Section 7', 'HW_V_RAND', 'hardware suspend: median update speed in the random sets, KB/s', f"{row6(HRD, 'hwsuspend', r'^rand')['kb']:.0f}", 'v70/s3_hw_rand2.csv'); put('Section 7', 'HW_RAND', 'hardware suspend: jobs missed in the random sets', row6(HRD, 'hwsuspend', r'^rand')['missed'], 'v70/s3_hw_rand2.csv')
F = [f'v50/s3_hw_app_r{k}.csv' for k in (1, 2, 3)]; H1 = bycond(F); c1 = [t for d in H1 if d['load'] == 'upd' for t in d['tasks'] if t[6] == 'F']; put('Section 7', 'HW_CNNM0', 'earlier series: deadlines of the CNN missed during the update', sum(int(t[12]) for t in c1), F); put('Section 7', 'HW_CNNN0', 'jobs of the CNN in these runs', sum(int(t[11]) for t in c1), F); put('Section 7', 'HW_OTHER0', 'earlier series: jobs of the control loop and the classifier missed', sum(int(t[12]) for d in H1 for t in d['tasks'] if t[6] in 'PM'), F); put('Section 7', 'HW_RUNS0', 'earlier series: runs of 10 s per load', len([d for d in H1 if d['load'] == 'upd']), F)
hm = bycond('v50/s3_hw_mlp.csv'); put('Section 7', 'HW_RAM', 'hardware suspend: jobs of the CNN with weights in RAM missed', sum(int(t[12]) for d in hm for t in d['tasks'] if t[6] == 'C'), 'v50/s3_hw_mlp.csv')
F = ['v70/s3_xr_app.csv', 'v70/s3_xr_app_2.csv', 'v70/s3_xr_app_3.csv']; XA = bycond(F); put('Section 7', 'XR_RESP', 'external RAM: longest response time of the control loop, ms', f"{max(int(t[14]) for d in XA for t in d['tasks'] if t[6] == 'P') / 1000:.2f}", F); put('Section 7', 'XR_MISS', 'external RAM: jobs missed, application set and random sets', sum(d['missed'] for d in XA) + sum(d['missed'] for d in bycond('v70/s3_xr_rand.csv')), F + ['v70/s3_xr_rand.csv'])
for l, k in (('upd', 'XR_V_UPD'), ('updblk', 'XR_V_BLK')): put('Section 7', k, f'external RAM: update speed, load {l}, KB/s', f"{np.mean([d['kb'] for d in XA if d['load'] == l]):.0f}", F)
def ps(f): q = [q for q in raw(f) if q[:2] == ['META', 'flash_id']][0]; return int(q[q.index('psram') + 1])
put('Section 7', 'XR_MB', 'external RAM taken by the copy of the program, MB', f"{(ps('v70/s3_psram_chip.csv') - ps('v70/s3_xr_app.csv')) / 2 ** 20:.0f}", ['v70/s3_psram_chip.csv', 'v70/s3_xr_app.csv'])
M = rec('v70/s3_xr_miss.csv', 'M'); er = [q for q in M if q[1] == 'erase']; put('Section 7', 'XR_READ', 'external RAM: direct reads during an erase with wrong values, %', f'{100 * sum(int(q[10]) for q in er) / sum(int(q[6]) for q in er):.0f}', 'v70/s3_xr_miss.csv')
g = [t for d in bycond('v70/s3_xr_xapp.csv') if d['load'] == 'upd' for t in d['tasks'] if t[6] == 'G']; put('Section 7', 'XR_WRONG', 'external RAM: wrong results of the CNN with directly mapped weights during an update', sum(int(t[20]) for t in g), 'v70/s3_xr_xapp.csv'); put('Section 7', 'XR_WALL', 'all results in these runs', sum(int(t[11]) - int(t[13]) for t in g), 'v70/s3_xr_xapp.csv')
F = [f'v50/{b}_isr_r{k}.csv' for b in RF for k in (2, 3)]; I = collections.defaultdict(list)
for b in RF:
    for k in (2, 3):
        for q in rec(f'v50/{b}_isr_r{k}.csv', 'I'): I[(b, q[2], int(q[4]))].append(tuple(int(x) for x in q[5:12]) + (q[3],))
upd = lambda m, T_, b=None: [x for (bb, mm, tt), v in I.items() for x in v if mm == m and tt == T_ and (b is None or bb == b) and x[7] != 'none']
put('Section 7', 'ISR_NMAX', 'interrupt test, unchanged driver: longest delay of a sample, ms', f'{max(x[2] for T_ in (2000, 1000, 500) for x in upd("native", T_)) / 1000:.0f}', F); v = upd('native', 500); put('Section 7', 'ISR_NLOST', 'interrupt test, unchanged driver, 0.5 ms: samples lost, %', f'{100 * sum(x[1] for x in v) / sum(x[0] + x[1] for x in v):.0f}', F)
put('Section 7', 'ISR_FLOST', 'interrupt test, FlashGate: samples lost', sum(x[1] for T_ in (2000, 1000, 500) for x in upd('sliced', T_)), F); put('Section 7', 'ISR_FMAX', 'interrupt test, FlashGate, 0.5 ms: longest delay, ms', f"{max(x[2] for x in upd('sliced', 500)) / 1000:.2f}", F); put('Section 7', 'ISR_F2', 'interrupt test, FlashGate, 2 ms: longest delay, ms', f"{max(x[2] for x in upd('sliced', 2000)) / 1000:.1f}", F)
for b, e, n in BOARDS: put('Section 7', 'ISR_V_' + e, 'interrupt test, FlashGate, 0.5 ms: update speed, KB/s, ' + n, f"{np.mean([x[5] / 1024 / 10 for x in upd('sliced', 500, b)]):.0f}", [f'v50/{b}_isr_r2.csv', f'v50/{b}_isr_r3.csv'])
put('Section 7', 'ISR_G', 'interrupt test, Gap, 0.5 ms: bytes stored', sum(x[5] for x in upd('gap', 500)), F); put('Section 7', 'ISR_GMAX', 'interrupt test, Gap: longest delay of a sample, µs', max(x[2] for T_ in (2000, 1000, 500) for x in upd('gap', T_)), F)

# ---------------------------------------------------------------- Section 8: longer slices; totals
for b, e, n in BOARDS:
    f = f'v70/{b}_main_min.csv'; g = collections.defaultdict(list)
    for d in bycond(f): g[int(re.match(r'smin(\d+)_', d['exp'])[1])].append(d)
    v = {k: med([d['kb'] for d in x]) for k, x in g.items()}; z = {k: sum(d['kb'] == 0 for d in x) for k, x in g.items()}; put('Section 8', f'SM_{e}_Z', 'sets without progress with shortest slices of 4 ms, ' + n, z[4000], f); put('Section 8', f'SM_{e}_2', 'the same with 2 ms, ' + n, z[2000], f); put('Section 8', f'SM_{e}_1', 'median speed with 1 ms at least as high as with 300 µs, ' + n, 'yes' if v[1000] >= v[300] else 'no', f); put('Section 8', f'SM_{e}_4', 'median speed with 4 ms lower by more than a third, ' + n, 'yes' if v[4000] < v[300] * 2 / 3 else 'no', f)
def final(rel): return not re.search(r'INCOMPLETE|pilot|_try|try\b|twotry|nokick|two_wrong_bounds', rel) and rel not in ('v50/esp32_ota.csv', 'v50/s3_ota.csv')
jobs = miss = 0; pc = ov = 0
for f in ALL:
    if f[:3] not in ('v50', 'v60', 'v70') or not final(f): continue
    for d in bycond(f):
        if d['mode'] == 'sliced' and not re.match(r'sens(25|50|75|90)_', d['exp']): jobs += d['jobs']; miss += d['missed']
        if d['mode'] in ('sliced', 'gap', 'server', 'tolerance') and 'ota' not in f: pc += d['slices'] + d['writes']; ov += d['over']
F = 'all complete logs in v50, v60 and v70 with the final settings'; put('Abstract', 'TOTAL_JOBS', 'jobs that ran beside flash work with FlashGate, none missed', f'{int(jobs / 1e5) / 10:.1f} million' if miss == 0 else f'{miss} missed', F); NOTE.append(f'jobs with FlashGate {jobs}, missed {miss}; slices and writes without the radio {pc}, longer than allowed {ov}')
put('Section 7', 'N_PIECES', 'slices and writes without the radio, in millions, none longer than allowed', f'{pc / 1e6:.1f}' if ov == 0 else f'{ov} too long', F + ', without the updates over Wi-Fi')
n4 = len({d['exp'] for d in R2['s3'] if d['mode'] == 'sliced'}) + len({d['exp'] for d in RD['s3'] if d['mode'] == 'sliced'}) + len({d['exp'] for d in SP['s3'] if d['mode'] == 'sliced'}) + len(W2['s3']); put('Abstract', 'N_SETS', 'random task sets on the boards: 200, 50 with shorter deadlines, 60 with short periods, 100 sporadic, 200 on both cores', n4, ['v70/s3_main_r*.csv', 'v70/s3_main_d.csv', 'v70/s3_spor.csv', 'v70/s3_two.csv'])
MD = {q[0]: q for f in ALL for q in raw(f) if q[0] == 'MODEL'}; NOTE.append('results that differ from the same network on a computer: ' + str({','.join(q) for f in ALL for q in raw(f) if q[0] == 'MODEL'}))

# ---------------------------------------------------------------- simulation
tot = collections.defaultdict(lambda: [0, 0, 0, 0]); jz = collections.defaultdict(list); cond = nop = wb = rb = 0; rw = rr = 0.0; allruns = 0
for l in open(SIM + '/summary.txt', encoding='utf-8'):
    p = l.split(' | ')[0]; m = re.search(r'chip (\w) sporadic ([\d.]+) .*? runs (\d+) jobs (\d+) missed (\d+) in (\d+) runs', l)
    if not m: continue
    for i in range(4): tot[p][i] += int(m[3 + i])
    allruns += int(m[3])
    if p == 'gate without J': jz[m[1]].append(100 * int(m[6]) / int(m[3]))
    if p == 'theorems':
        c = re.search(r'condition holds (\d+), no progress (\d+) \(of all (\d+)\), wait above bound (\d+), longest wait/bound ([\d.]+) \| requests (\d+), above bound (\d+), longest time/bound ([\d.]+)', l); cond += int(c[1]); nop += int(c[2]); wb += int(c[4]); rb += int(c[7]); rw = max(rw, float(c[5])); rr = max(rr, float(c[8]))
SF = 'simulation/summary.txt'; q = tot['theorems']; put('Section 7', 'SIM_P', 'simulated runs with FlashGate on one or both cores', f'{q[0] / 1e6:.1f} million', SF); put('Section 7', 'SIM_JOBS', 'jobs in these runs, in billions, none missed', f'{q[1] / 1e9:.1f}' if q[2] == 0 else 'missed', SF); put('Section 7', 'SIM_TOLR', 'simulated runs with Tolerance, in millions, no job missed', f"{tot['tolerance'][0] / 1e6:.1f}" if tot['tolerance'][2] == 0 else 'missed', SF)
put('Section 7', 'SIM_GAPJ', 'jobs missed with Gap although J is set to zero', tot['gap rule without J'][2], SF)
for c, e in (('s', 'S'), ('e', 'E')): put('Section 7', f'SIM_J0{e}_LO', 'sets that lose jobs with J = 0, lowest, %, ' + ('ESP32-S3' if c == 's' else 'ESP32'), f'{min(jz[c]):.0f}', SF); put('Section 7', f'SIM_J0{e}_HI', 'the same, highest, %', f'{max(jz[c]):.0f}', SF)
put('Section 7', 'SIM_PC', 'simulated runs that meet the condition of Theorem 2', f'{cond / 1e6:.2f} million', SF); put('Section 7', 'SIM_BAD', 'of these without progress, waits and requests above the bound', f'{nop} {wb} {rb}', SF); put('Section 7', 'SIM_NEAR', 'longest wait and request within 1% of the bound', 'yes' if .99 <= rw <= 1 and .99 <= rr <= 1 else 'no', SF)
SPD = {}
for c, e in (('s', 'S3'), ('e', 'E32')):
    for p in ('0', '0.5'):
        d = collections.defaultdict(dict); u = {}
        for l in open(f'{SIM}/speed_{c}_{p}.csv'):
            x = l.strip().split(','); d[int(x[1])][int(x[6])] = int(x[9]); u[int(x[1])] = float(x[4]); assert int(x[8]) == 0 or int(x[6]) not in (3, 5, 6, 7, 8)
        SPD[(e, p)] = (d, u); allruns += sum(map(len, d.values()))
rt = lambda d, m: med([v[3] / v[m] for v in d.values() if v[m] > 0 and v[3] > 0])      # 3 FlashGate, 5 Gap, 6 Server, 7 Tolerance, 8 exact slack
for e, n in (('S3', 'ESP32-S3'), ('E32', 'ESP32')): put('Section 7', 'SIM_W_' + e, 'simulated speed of FlashGate over Gap, periodic sets, median, ' + n, f"{rt(SPD[(e, '0')][0], 5):.2f}", 'simulation/speed_*_0.csv'); put('Section 7', 'SIM_SP_' + e, 'the same with every second task sporadic, ' + n, f"{rt(SPD[(e, '0.5')][0], 5):.1f}", 'simulation/speed_*_0.5.csv')
g = [100 * (rt(d, 7) - 1) for d, _ in SPD.values()]; F = 'simulation/speed_*.csv'; put('Section 7', 'SIM_T_LO', 'simulated gain of FlashGate over Tolerance, lowest median, %', f'{min(g):.0f}', F); put('Section 7', 'SIM_T_HI', 'the same, highest median, %', f'{max(g):.0f}', F)
nall = sum(len(d) for d, _ in SPD.values()); z7 = [u[k] for d, u in SPD.values() for k in d if d[k][7] == 0]; put('Section 7', 'SIM_Z_TOL', 'simulated sets without progress with Tolerance, %', f'{100 * len(z7) / nall:.1f}', F); put('Section 7', 'SIM_Z_FG', 'the same with FlashGate, %', f'{100 * sum(d[k][3] == 0 for d, _ in SPD.values() for k in d) / nall:.1f}', F); put('Section 7', 'SIM_Z_U', 'most of the sets without progress with Tolerance have a utilization above 0.75', 'yes' if np.mean([x > .75 for x in z7]) > .5 else 'no', F)
ex = [100 * np.mean([v[8] > 1.01 * v[3] for v in d.values() if v[3] > 0]) for d, _ in SPD.values()]; put('Section 7', 'EXS_LO', 'sets in which the exact slack is more than 1% faster, lowest, %', f'{min(ex):.0f}', F); put('Section 7', 'EXS_HI', 'the same, highest, %', f'{max(ex):.0f}', F)
put('Section 1', 'SIM_ALL', 'simulated runs of all kinds', f'{allruns / 1e6:.1f} million', ['simulation/summary.txt', 'simulation/speed_*.csv'])
for l in open(SIM + '/share_by_utilization.csv'):
    x = l.strip().split(',')
    if x[1] == '0.10 to 0.75': e = 'S3' if x[0] == 's' else 'E32'; put('Section 7', 'P_U75_' + e, 'simulated sets with a utilization of 0.10 to 0.75 that meet the condition, %, ' + ('ESP32-S3' if e == 'S3' else 'ESP32'), f'{100 * float(x[2]):.0f}', 'simulation/share_by_utilization.csv')
dv = []
for b in RF:
    g = collections.defaultdict(list)
    for l in open(f'{SIM}/board_sets_{b}.csv'): x = l.strip().split(','); g[int(x[6])].append(int(x[9]) / 2 / 1024)
    for k, m in ((3, 'sliced'), (5, 'gap'), (6, 'server'), (7, 'tolerance')): dv.append(abs(med(g[k]) / row6(R2[b], m, r'^rand')['kb'] - 1) * 100)
put('Section 7', 'SIM_DEV', 'simulated against measured median speed on the sets of the boards, largest difference, %, rounded up', math.ceil(max(dv)), ['simulation/board_sets_s3.csv', 'simulation/board_sets_esp32.csv'] + RF['s3'] + RF['esp32'])

# ---------------------------------------------------------------- exhaustive check
best = {}; vio = 0
for f in ('out.txt', 'out2.txt'):
    for l in open(f'{EXH}/{f}'):
        m = re.match(r'mode (\d) tasks (\d) Tmax (\d+) J (\d) delta (\d) eps (\d) what (\d) tasks on core 0 (\d).*?sets (\d+), states (\d+).*?violated in (\d+)', l)
        if not m: continue
        k = tuple(m[i] for i in (1, 2, 4, 5, 6, 7, 8)); v = (int(m[3]), int(m[9]), int(m[10])); vio += int(m[11]); best[k] = max(best.get(k, (0, 0, 0)), v)      # a larger longest period contains the smaller ones
F = ['exhaustive_check/out.txt', 'exhaustive_check/out2.txt']; put('Section 3', 'EX_SETS', 'cases of the exhaustive check', f'{sum(v[1] for v in best.values()) / 1e6:.1f} million', F); put('Section 3', 'EX_STATES', 'states visited', f'{sum(v[2] for v in best.values()) / 1e9:.1f} billion', F); put('Section 3', 'EX_N', 'largest number of tasks in the exhaustive check', ['', 'one', 'two', 'three', 'four', 'five'][max(int(k[1]) for k in best)], F); put('Section 3', 'EX_VIOL', 'cases with a missed deadline or a wait above its bound', vio, F)

# ---------------------------------------------------------------- comparison with the paper
PV = json.load(open(HERE + '/paper_values.json', encoding='utf-8')) if os.path.exists(HERE + '/paper_values.json') else {}
bad = 0; seen = set()
with open(HERE + '/evidence.csv', 'w', newline='', encoding='utf-8-sig') as f:
    w = csv.writer(f); w.writerow(['place in the paper', 'what the number says', 'printed in the paper', 'from the logs', 'agrees', 'log files', 'key'])
    for place, key, what, val, files in OUT:
        p = PV.get(key); eq = '' if p is None else 'yes' if p == val else 'NO'; bad += eq == 'NO'; seen.add(key); w.writerow([place, what, p if p is not None else '', val, eq, files, key])
        if eq == 'NO': print('DIFFERS', key, '| paper', p, '| logs', val, '|', what)
print(len(OUT), 'numbers recomputed,', sum(k in PV for k in seen), 'compared with the paper,', bad, 'differ'); print('in the paper but not recomputed here:', sorted(k for k in PV if k not in seen)); print('recomputed without a printed value:', [k for k in dict.fromkeys(x[1] for x in OUT) if k not in PV]); print(*NOTE, sep='\n')
