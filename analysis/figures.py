#!/usr/bin/env python3
"""Draws the seven figures of the paper from the raw logs and the results of the simulation.

usage: python3 figures.py [results folder] [simulation folder] [output folder]

Needs Python 3, numpy and matplotlib. The font of the paper is Liberation Sans; another font is taken if it is missing.
"""
import sys, os, re, math, collections, statistics as st
import numpy as np, matplotlib as mpl
mpl.use('Agg')
import matplotlib.pyplot as plt
from matplotlib.patches import FancyBboxPatch

HERE = os.path.dirname(os.path.abspath(__file__))
R = sys.argv[1] if len(sys.argv) > 1 else HERE + '/../results'
SIM = sys.argv[2] if len(sys.argv) > 2 else HERE + '/../simulation'
OUT = sys.argv[3] if len(sys.argv) > 3 else HERE + '/figures'
os.makedirs(OUT, exist_ok=True)
WIN = 119 / 25.4                                                             # 119 mm, the width of the text of the journal
NB = {'s3': 'ESP32-S3', 'esp32': 'ESP32'}
CB = {'s3': '#1F4E9E', 'esp32': '#C2570C'}
CM = {'sliced': '#1F4E9E', 'gap': '#2E8B57', 'server': '#C2570C'}
MK = {'sliced': 'o', 'gap': '^', 'server': 'P', 'native': 's', 'idle': 'D'}
mpl.rcParams.update({'font.family': 'sans-serif', 'font.sans-serif': ['Liberation Sans', 'Arial', 'Helvetica', 'DejaVu Sans'], 'font.size': 9, 'axes.labelsize': 9, 'legend.fontsize': 8, 'legend.frameon': False, 'xtick.labelsize': 8, 'ytick.labelsize': 8,
                     'xtick.major.size': 3, 'ytick.major.size': 3, 'xtick.major.width': .6, 'ytick.major.width': .6, 'axes.spines.top': False, 'axes.spines.right': False, 'axes.linewidth': .8, 'lines.linewidth': 1.2, 'patch.linewidth': .6, 'ps.fonttype': 42, 'pdf.fonttype': 42})

# ---------------------------------------------------------------- reading the logs
_cache = {}
def raw(rel):
    if rel not in _cache:
        with open(f'{R}/{rel}', encoding='utf-8', errors='replace') as f: _cache[rel] = [l.rstrip('\r\n').split(',') for l in f if l.strip() and not l.startswith('#')]
    return _cache[rel]
def rec(files, tag): return [q for f in ([files] if isinstance(files, str) else files) for q in raw(f) if q[0] == tag]
def bycond(files):
    out = []
    for f in ([files] if isinstance(files, str) else files):
        t = collections.defaultdict(list)
        for q in raw(f):
            if q[0] == 'T' and len(q) >= 21: t[q[1]].append(q)
        for q in raw(f):
            if q[0] == 'S' and len(q) >= 21: out.append(dict(file=f, cond=int(q[1]), exp=q[2], mode=q[3], load=q[4], kb=int(q[11]) / int(q[5]) * 1000 / 1024, tasks=t[q[1]]))
    return out
def med(v): return float(np.median(v))
def util(d): return sum(int(t[9]) / int(t[7]) for t in d['tasks'])
def tmin(d): return min(int(t[7]) for t in d['tasks']) / 1000
def two(h, left=.115, right=.985, bottom=.2, top=.92, gap=.135, sharey=False):
    """two panels side by side"""
    fig = plt.figure(figsize=(WIN, h)); w = (right - left - gap) / 2; a = fig.add_axes([left, bottom, w, top - bottom]); return fig, a, fig.add_axes([left + w + gap, bottom, w, top - bottom], sharey=a if sharey else None)
def letter(fig, ax, t, x=.012): fig.text(x, ax.get_position().y1 + .012, t, fontsize=9, fontweight='bold', ha='left', va='bottom')
def save(fig, n):
    fig.savefig(f'{OUT}/Fig{n}.png', dpi=600); fig.savefig(f'{OUT}/Fig{n}.eps'); plt.close(fig); print('Fig.', n)

def fig1():
    """structure (a) and two recorded timelines of 40 ms (b, c)"""
    f = 'v50/s3_app_r1.csv'; J = collections.defaultdict(list); F = collections.defaultdict(list); T = {(int(q[1]), int(q[5])): int(q[7]) for q in rec(f, 'T') if q[2] == 'appdump'}
    for q in raw(f):
        if q[0] == 'J' and len(q) == 6: J[int(q[1])].append(tuple(map(int, q[2:])))
        if q[0] == 'F' and len(q) == 6: F[int(q[1])].append((q[2], int(q[3]), int(q[4]), int(q[5])))
    fig = plt.figure(figsize=(WIN, 3.72)); ax = fig.add_axes([.042, .645, .943, .335]); ax.set_xlim(-1, 101); ax.set_ylim(0, 43); ax.axis('off')
    def box(x, y, w, h, t, c='#EEF2F8', e='#4A5568'): ax.add_patch(FancyBboxPatch((x, y), w, h, boxstyle='round,pad=0.2,rounding_size=1', fc=c, ec=e, lw=.9, clip_on=False)); ax.text(x + w / 2, y + h / 2, t, ha='center', va='center', fontsize=8)
    ax.text(0, 38.8, 'Core 0: flash users', fontsize=8.5, va='bottom'); ax.text(100, 38.8, 'Core 1: real-time tasks', fontsize=8.5, va='bottom', ha='right')
    for i, t in enumerate(['Partition\ncalls', 'NVS\nsettings', 'LittleFS\nfiles', 'Update\nlibrary']): box(i * 16.5, 25.5, 14.5, 11.5, t)
    box(0, 13, 64, 8.5, 'FlashGate: slack test, pieces, sliced erase', '#D6E4F5', '#1F4E9E'); box(0, 1, 64, 8, 'Flash driver of the SDK and flash chip'); box(71, 25.5, 29, 11.5, 'Control, classifier,\nCNN')
    ar = dict(arrowstyle='-|>', lw=.9, color='#4A5568', shrinkA=0, shrinkB=0)
    for i in range(4): ax.annotate('', (i * 16.5 + 7.25, 21.9), (i * 16.5 + 7.25, 25.2), arrowprops=ar)
    ax.annotate('', (32, 9.4), (32, 12.7), arrowprops=ar); ax.plot([85.5, 85.5], [25.3, 17.2], color='#4A5568', lw=.9); ax.annotate('', (64.6, 17.2), (85.5, 17.2), arrowprops=ar); ax.text(75.5, 12.4, 'end of each job', fontsize=8, ha='center', va='center')
    fig.text(.0203, .645 + .335 * 38.8 / 43, 'a', fontsize=9, fontweight='bold', ha='left', va='bottom'); t0 = 300000; L = 40000
    for k, c in enumerate((21, 23)):                                        # run 21: unchanged driver, run 23: FlashGate
        a = fig.add_axes([.135, .385 - .275 * k, .85, .225])
        for tk, y in ((0, 3), (1, 2), (2, 1)):
            for r in np.arange(0, L + 1, T[(c, tk)]): a.plot([r / 1000] * 2, [y - .42, y + .42], color='#999', lw=.6, zorder=1.5)
            for (task, kk, s, e) in J[c]:
                if task == tk and e > t0 and s < t0 + L: w = max((e - s) / 1000, .12); a.add_patch(plt.Rectangle(((s - t0) / 1000, y - .35), w, .7, fc={0: '#1F4E9E', 1: '#2E8B57', 2: '#9FB4D8'}[tk], ec='white' if w > .4 else 'none', lw=.7 if w > .4 else 0, zorder=2))
        for (kd, s, d, n) in F[c]:
            if s + d > t0 and s < t0 + L: a.add_patch(plt.Rectangle(((s - t0) / 1000, -.35), d / 1000, .7, fc='#C2570C', ec='white', lw=.25, zorder=2)); a.add_patch(plt.Rectangle(((s - t0) / 1000, .45), d / 1000, 3.1, fc='#F7E9E0', ec='none', zorder=1))
        a.set_xlim(0, L / 1000); a.set_ylim(-.5, 3.6); a.set_yticks([3, 2, 1, 0]); a.set_yticklabels(['Control', 'Classifier', 'CNN', 'Flash']); a.tick_params(axis='y', length=0); a.text(-.135, 1.0, 'bc'[k], transform=a.transAxes, fontsize=9, fontweight='bold', ha='left', va='center')
        if k: a.set_xlabel('Time (ms)')
        else: a.set_xticklabels([])
    save(fig, 1)

def fig2():
    """working time of the chip for one erase in slices, relative to the same erase in one piece; medians of at least 10 erases"""
    fig = plt.figure(figsize=(WIN, 2.2)); a = fig.add_axes([.115, .2, .87, .77])
    for b, mk in (('s3', 'o'), ('esp32', '^')):
        N = [(int(q[1]), int(q[6])) for q in rec(f'v30/{b}_short.csv', 'N') if q[5] == '1']; L = [(int(q[1]), int(q[5])) for q in rec([f'v30/{b}_slices.csv', f'v30/{b}_slices_r2.csv'], 'L')]; base = med([y for x, y in L if x == 40000]); d = collections.defaultdict(list)
        for x, y in N + [q for q in L if q[0] < 40000]: d[x].append(y)
        X = sorted(k for k, v in d.items() if len(v) >= 10); a.plot(X, [med(d[k]) / base for k in X], color=CB[b], marker=mk, ms=3.8, label=f'{NB[b]}, 4 KB')
        U = collections.defaultdict(list); B = []
        for q in rec(f'v50/{b}_bslices.csv', 'U'): B.append(int(q[6])) if q[1] == '0' else U[int(q[1])].append(int(q[5]))
        X = sorted(U); a.plot(X, [med(U[k]) / med(B) for k in X], color=CB[b], marker=mk, mfc='white', ms=3.8, ls='--', label=f'{NB[b]}, 64 KB')
    a.axvline(300, color='#777', lw=.8, ls=':'); a.text(318, 2.3, 'shortest slice\nof the gate', fontsize=8); a.set_xscale('log'); a.set_xticks([50, 100, 300, 1000, 3000, 10000]); a.set_xticklabels(['50 µs', '100 µs', '300 µs', '1 ms', '3 ms', '10 ms']); a.minorticks_off(); a.set_xlabel('Slice length'); a.set_ylabel('Relative working time')
    a.set_yticks([1, 1.5, 2, 2.5, 3]); a.set_ylim(.9, 3.1); a.axhline(1, color='#bbb', lw=.6, zorder=0); a.legend(loc='upper right'); save(fig, 2)

def fig3():
    """early starts against the phase of the end of the stall (a); delay of jobs released during a stall, every eighth point without delay (b)"""
    fig, a, c = two(2.2, left=.125, gap=.155)
    for b, m in (('s3', 'o'), ('esp32', '^')): y = [(int(q[5]) / 1000, int(q[3])) for q in rec(f'v40/{b}_early.csv', 'Y')]; a.plot([p[0] for p in y], [p[1] for p in y], m, color=CB[b], ms=2.6, mew=0, label=NB[b])
    a.set_xlabel('Phase of stall end (ms)'); a.set_ylabel('Earliest start (µs)'); a.legend(loc='lower right', handletextpad=.1); a.set_xlim(-.03, 1.03); a.set_ylim(-540, 30)
    x = [tuple(map(int, q[1:])) for q in rec('v50/s3_late10k.csv', 'X')]
    for k, cc in ((1, '#2E8B57'), (0, '#C2570C')):
        g = [r for r in x if r[0] == k]; o = [r for r in g if r[4] > 100]; q = [r for r in g if r[4] <= 100][::8]; c.plot([r[3] / 1000 for r in q], [r[4] for r in q], '.' if k else 'x', color=cc, ms=2 if k else 2.5, mew=.5, zorder=1 if k else 0)
        if o: c.plot([r[3] / 1000 for r in o], [r[4] for r in o], 'x', color=cc, ms=7, mew=1.6)
    c.plot([], [], 'x', color='#C2570C', ms=6, mew=1.4, label='without interrupt'); c.plot([], [], 'o', color='#2E8B57', ms=3, label='with interrupt'); c.legend(loc='upper right', handletextpad=.1); c.set_ylim(-20, 800); c.set_xlim(0, 2.5); c.set_yticks([0, 200, 400, 600]); c.set_xlabel('Stall end after release (ms)'); c.set_ylabel('Start after stall (µs)')
    letter(fig, a, 'a'); letter(fig, c, 'b', c.get_position().x0 - .125); save(fig, 3)

def pairs(D, E=None):
    """shortest period and speed of FlashGate over Gap for every set"""
    g = {d['exp']: d for d in D if d['mode'] == 'gap'}; return [(tmin(d), d['kb'] / g[d['exp']]['kb']) for d in D if d['mode'] == 'sliced' and d['exp'] in g and g[d['exp']]['kb'] * 2 >= 4]
def groups(q, n=5):
    """neighbouring periods are joined until a group has at least n sets"""
    g = collections.defaultdict(list); out, cur = [], []
    for x, y in q: g[x].append(y)
    for x in sorted(g):
        cur += [(x, v) for v in g[x]]
        if len(cur) >= n: out.append((st.median(a for a, _ in cur), st.median(v for _, v in cur))); cur = []
    return out
def fig4():
    """median update speed over the utilization on the ESP32-S3 (a); speed of FlashGate over Gap by shortest period (b); points measured, lines simulated"""
    fig, a, c = two(2.35, left=.105, gap=.13); D = {b: [d for d in bycond([f'v70/{b}_main_r{k}.csv' for k in (1, 2, 3, 4)]) if re.match(r'rand\d+$', d['exp'])] for b in NB}; M = {(d['exp'], d['mode']): d for d in D['s3']}; U = {e: util(d) for (e, m), d in M.items() if m == 'sliced'}; k = lambda u: min(int((u - .1) / .1), 6)
    sim = {}
    for l in open(f'{SIM}/board_sets_s3.csv'): x = l.strip().split(','); sim[(f'rand{x[1]}', {'3': 'sliced', '5': 'gap', '6': 'server'}.get(x[6]))] = int(x[9]) / 2 / 1024
    for m, ls, nm in (('sliced', '-', 'FlashGate'), ('gap', '--', 'Gap'), ('server', ':', 'Server')):
        G = [[e for e in U if k(U[e]) == i] for i in range(7)]; X = [med([U[e] for e in g]) for g in G]; a.plot(X, [med([sim[(e, m)] for e in g]) for g in G], ls, color=CM[m]); a.plot(X, [med([M[(e, m)]['kb'] for e in g]) for g in G], MK[m], color=CM[m], ms=4.5, label=nm)
    a.set_xlabel('Utilization of the tasks'); a.set_ylabel('Update speed (KB/s)'); a.set_ylim(0, 120); a.set_xlim(.08, .8); a.legend(loc='upper right', handletextpad=.2); a.set_xticks([.2, .4, .6, .8])
    sr = [l.strip().split(',') for l in open(f'{SIM}/ratio_by_shortest_period.csv')][1:]
    for b, ls, mk in (('s3', '-', 'o'), ('esp32', '--', '^')):
        for kind in ('periodic', 'sporadic'):
            q = [(float(x[2]), float(x[3])) for x in sr if x[0] == b and x[1] == kind]; c.plot([x for x, _ in q], [y for _, y in q], ls, color=CB[b], lw=1.1)
            p = groups(pairs(D[b]) + pairs([d for d in bycond(f'v70/{b}_main_d.csv') if d['exp'].startswith('rst')]) if kind == 'periodic' else pairs([d for d in bycond(f'v70/{b}_spor.csv') if re.match(r'spo\d+$', d['exp'])]))
            c.plot([x for x, _ in p], [y for _, y in p], mk, color=CB[b], ms=4.5, mfc=CB[b] if kind == 'periodic' else 'white', mew=1, label=NB[b] if kind == 'periodic' else None)
    c.axhline(1, color='#999', lw=.7); c.set_xscale('log'); c.set_yscale('log'); c.set_xticks([1, 2, 5, 10, 20]); c.set_xticklabels(['1', '2', '5', '10', '20']); c.set_yticks([1, 2, 3, 5, 10]); c.set_yticklabels(['1', '2', '3', '5', '10']); c.minorticks_off(); c.set_xlim(.9, 42); c.set_ylim(.85, 11); c.set_xlabel('Shortest period (ms)'); c.set_ylabel('Speed relative to Gap')
    c.text(40, 3.0, 'half of the\ntasks sporadic', fontsize=8, ha='right', va='bottom'); c.text(40, 1.12, 'all periodic', fontsize=8, ha='right', va='bottom'); c.legend(loc='upper right', handletextpad=.2); letter(fig, a, 'a'); letter(fig, c, 'b', c.get_position().x0 - .1); save(fig, 4)

def fig5():
    """longest response time (a) and update speed (b) over the deadline of the control job; one run of 10 s per value"""
    fig, a, c = two(2.05, left=.09, gap=.135, bottom=.21)
    for b, m, ls in (('s3', 'o', '-'), ('esp32', '^', '--')):
        D = bycond(f'v70/{b}_dl2.csv'); x = sorted((int(d['tasks'][0][8]) / 1000, int(d['tasks'][0][14]) / 1000, d['kb']) for d in D if d['mode'] == 'sliced'); kw = dict(color=CB[b], ms=4.2, label=NB[b], mfc='white' if b == 'esp32' else CB[b])
        a.plot([p[0] for p in x], [p[1] for p in x], m + ls, **kw); c.plot([p[0] for p in x], [p[2] for p in x], m + ls, **kw); c.axhline([d['kb'] for d in D if d['mode'] == 'gap'][0], color=CB[b], lw=1, ls=':')
    a.plot([0, 5], [0, 5], color='#777', lw=.8, ls=':'); a.text(1.1, 3.1, 'deadline', fontsize=8, color='#555'); a.set_xlabel('Control deadline (ms)'); a.set_ylabel('Longest response (ms)'); a.legend(loc='lower right'); c.plot([], [], color='#555', lw=1, ls=':', label='gap rule'); c.set_ylim(0, 120); c.set_xlim(0, 5.3); a.set_xlim(-.1, 5.3); a.set_ylim(-.1, 5.3)
    c.set_xlabel('Control deadline (ms)'); c.set_ylabel('Update speed (KB/s)'); c.legend(loc='lower right'); a.set_xticks(range(6)); c.set_xticks(range(6)); a.set_yticks(range(6)); letter(fig, a, 'a'); letter(fig, c, 'b', c.get_position().x0 - .11); save(fig, 5)

def fig6():
    """largest angle of the simulated pendulum in three runs of 10 s"""
    fig, a0, a1 = two(2.2, left=.105, gap=.05, sharey=True); Ls = [4, 8, 15, 30, 60]
    for a, b in ((a0, 's3'), (a1, 'esp32')):
        d = collections.defaultdict(float)
        for r in (1, 2, 3):
            f = f'v50/{b}_ctrl_r{r}.csv'; ex = {q[1]: int(q[2][4:]) for q in rec(f, 'S') if q[2].startswith('ctrl')}
            for q in rec(f, 'P'): k = (q[3], q[2], ex[q[1]]); d[k] = max(d[k], float(q[5]))
        for l, m, n, cc, ls in (('updblk', 'native', 'Native, 64 KB', '#8C8C8C', '-'), ('updblk', 'idle', 'Idle, 64 KB', '#B08A3C', '-'), ('upd', 'native', 'Native, 4 KB', '#8C8C8C', '--'), ('updblk', 'sliced', 'FlashGate, 64 KB', '#1F4E9E', '-'), ('none', 'native', 'No flash work', 'black', ':')):
            a.plot(range(5), [d[(l, m, x)] for x in Ls], ls, marker=MK[m] if l != 'none' else None, color=cc, ms=3.8, mfc='white' if l == 'upd' else cc, label=n)
        a.set_xticks(range(5)); a.set_xticklabels(Ls); a.set_xlabel('Pendulum length (cm)')
    a0.set_ylabel('Largest angle (rad)'); a1.legend(loc='upper right', bbox_to_anchor=(1.03, 1.03)); a0.set_ylim(0, .72); a0.set_yticks([0, .2, .4, .6]); a1.tick_params(labelleft=False); letter(fig, a0, 'a'); letter(fig, a1, 'b', a1.get_position().x0 - .02); save(fig, 6)

# ---------------------------------------------------------------- Fig. 7: Theorem 2
CHIP = {'s3': dict(J=600, page=403), 'esp32': dict(J=200, page=695)}; DEL, EPS, SUS = 100, 50, 100
def up(a, b): return -((-a) // b)
def sigma(ts, i, J):
    T, D, C = ts[i]; lim = D + 4 * max(t[0] for t in ts) + J; ys = [(D, False)]
    for Tj, Dj, Cj in ts[:i]: ys += [(k * Tj - J, True) for k in range(0, (lim + J) // Tj + 2) if D <= k * Tj - J <= lim]
    return min(y - C - sum(((y + J) // Tj + 1 if r else up(y + J, Tj)) * Cj for Tj, Dj, Cj in ts[:i]) for y, r in ys)
def bound(ts, J, F):
    x = F + sum(c for T, D, c in ts)
    while True:
        y = F + sum(up(x + J + D, T) * c for T, D, c in ts)
        if y <= x: return x
        x = y
def worst(b):
    """for every set that meets the condition: time and bound of the request that came closest to its bound, in ms"""
    out = []; J, page = CHIP[b]['J'], CHIP[b]['page']
    for f in [f'v70/{b}_main_r{k}.csv' for k in (1, 2, 3, 4)] + [f'v70/{b}_main_d.csv', f'v70/{b}_main_min.csv']:
        rq = collections.defaultdict(list)
        for q in rec(f, 'RQ'): rq[int(q[1])].append(tuple(map(int, q[2:6])))
        for d in bycond(f):
            if d['mode'] != 'sliced' or d['exp'].startswith('smin300_'): continue
            ts = [(int(t[7]), int(t[8]), int(t[10])) for t in d['tasks']]; m = re.match(r'smin(\d+)_', d['exp'])
            if DEL + EPS + max((int(m[1]) if m else 300) + SUS, page) > min(sigma(ts, i, J) for i in range(len(ts))): continue
            s = None; v = []
            for kind, t, n, F in rq[d['cond']]:
                if kind == 0: s = (t, n, F)
                elif s: v.append((t - s[0], bound(ts, J, F - s[2] + (n - s[1]) * (DEL + EPS))))
            if v: x = max(v, key=lambda p: p[0] / p[1]); out.append((x[0] / 1000, x[1] / 1000))
    return out
def fig7():
    """time of update requests against the bound of Theorem 2 (a); share of the simulated sets that meet the condition (b)"""
    fig, a, c = two(2.35, left=.125, right=.972, gap=.155); s = [(float(x[2]) / 1000, float(x[1]) / 1000) for x in [l.strip().split(',') for l in open(SIM + '/requests.csv')][1:]]; s = [p for p in s if p[1] <= 2000 and p[0] <= 5000][::4]; a.plot([p[0] for p in s], [p[1] for p in s], '.', color='#BDBDBD', ms=1.8, mew=0, label='simulated', zorder=1)
    for b, mk in (('s3', 'o'), ('esp32', '^')): o = worst(b); a.plot([x[1] for x in o], [x[0] for x in o], mk, color=CB[b], ms=2.8, mew=.5, mfc='none', label=NB[b], zorder=3)
    a.plot([5, 20000], [5, 20000], color='#444', lw=.9, ls=':', zorder=2); a.set_xscale('log'); a.set_yscale('log'); a.set_xlim(18, 5600); a.set_ylim(18, 5600); a.set_xticks([100, 1000]); a.set_xticklabels(['100', '1000']); a.set_yticks([100, 1000]); a.set_yticklabels(['100', '1000']); a.minorticks_off()
    a.text(270, 640, 'bound', fontsize=8, color='#444', rotation=45, ha='center', va='center'); a.set_xlabel('Bound of Theorem 2 (ms)'); a.set_ylabel('Time of a request (ms)'); h, l = a.get_legend_handles_labels(); a.legend([h[1], h[2], h[0]], [l[1], l[2], l[0]], loc='upper left', bbox_to_anchor=(0, 1.03), markerscale=1.8, handletextpad=.2, borderaxespad=.1, labelspacing=.3)
    q = [x for x in (l.strip().split(',') for l in open(SIM + '/share_by_utilization.csv')) if re.fullmatch(r'0\.\d', x[1])]
    for b, k, mk in (('s3', 's', 'o-'), ('esp32', 'e', '^--')): c.plot([float(x[1]) for x in q if x[0] == k], [100 * float(x[2]) for x in q if x[0] == k], mk, color=CB[b], ms=4, label=NB[b], mfc=CB[b] if b == 's3' else 'white')
    c.set_xlabel('Utilization of the tasks'); c.set_ylabel('Sets that meet the\ncondition (%)'); c.set_ylim(0, 106); c.set_xlim(0, 1); c.set_xticks([0, .2, .4, .6, .8, 1]); c.legend(loc='lower left'); letter(fig, a, 'a'); letter(fig, c, 'b', c.get_position().x0 - .14); save(fig, 7)

for f in (fig1, fig2, fig3, fig4, fig5, fig6, fig7): f()
