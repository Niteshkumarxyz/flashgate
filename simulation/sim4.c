// Simulation of one or two cores with fixed-priority tasks, periodic or sporadic, and of flash work that stops them. Times in us.
// Checks: no missed deadline (Theorem 1), longest wait for a piece and time of whole requests against their bounds (Theorem 2), one core and both cores.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>
#include <stddef.h>
#define MAXN 8
#define RING 512
typedef int64_t i64;
typedef struct { i64 T, D, C, B; int sp; } Task;
typedef struct { int n; Task t[MAXN]; double U; } Set;
typedef struct { i64 done[MAXN], rel[MAXN], left[MAXN]; i64 arr[MAXN][RING]; i64 now, miss, jobs, work; int frac, tightArr; uint64_t rng; } Core;   // rel: jobs released so far; work: time spent on jobs
static i64 Jreal = 0, Jgate = 0;
enum { NATIVE, IDLE, WHOLE, SLICED, FIXED, GAP, SERVER, BLOCK, EXACT, BLOCKS, GAPTOL };   // BLOCK: a piece may start whenever no job is open, up to the blocking tolerance of the set; EXACT: the exact slack instead of the estimate; BLOCKS: like BLOCK with sigma; GAPTOL: like BLOCK, but the tolerance counts from the next release
static uint64_t sm(uint64_t *s) { uint64_t z = (*s += 0x9E3779B97F4A7C15ull); z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull; z = (z ^ (z >> 27)) * 0x94D049BB133111EBull; return z ^ (z >> 31); }
static double uf(uint64_t *s) { return (sm(s) >> 11) * (1.0 / 9007199254740992.0); }
static i64 jobC(Core *c, const Task *t) { if (!c->frac) return t->C; i64 x = (i64)(t->C * (0.3 + 0.7 * uf(&c->rng))); return x < 1 ? 1 : x; }
static inline i64 relT(const Core *c, const Set *s, int i, i64 k) { return s->t[i].sp ? c->arr[i][k % RING] : k * s->t[i].T; }
static i64 dist(Core *c, const Task *t) { if (c->tightArr && uf(&c->rng) < 0.7) return t->T; return t->T + (i64)(uf(&c->rng) * t->T); }   // tightArr: most arrivals as early as allowed
static void coreInit(Core *c, const Set *s, int frac, uint64_t seed, int tightArr) {
  memset(c, 0, sizeof *c); c->frac = frac; c->rng = seed; c->tightArr = tightArr;
  for (int i = 0; i < s->n; i++) { c->left[i] = jobC(c, &s->t[i]); if (s->t[i].sp) { c->arr[i][0] = tightArr ? 0 : (i64)(uf(&c->rng) * s->t[i].T); c->rel[i] = 0; } else c->rel[i] = 1; }
}
static inline void releases(Core *c, const Set *s, i64 t, i64 J) { for (int i = 0; i < s->n; i++) { if (s->t[i].sp) while (c->arr[i][c->rel[i] % RING] <= t) { c->rel[i]++; c->arr[i][c->rel[i] % RING] = c->arr[i][(c->rel[i] - 1) % RING] + dist(c, &s->t[i]); } else { i64 k = (t + J) / s->t[i].T + 1; if (k > c->rel[i]) c->rel[i] = k; } } }
static inline i64 nextRel(const Core *c, const Set *s) { i64 m = INT64_MAX; for (int i = 0; i < s->n; i++) { i64 r = relT(c, s, i, c->rel[i]); if (r < m) m = r; } return m; }
static inline int top(const Core *c, const Set *s) { int i = 0; while (i < s->n && c->rel[i] <= c->done[i]) i++; return i; }
static i64 nextEvent(Core *c, const Set *s) { const int i = top(c, s); i64 nr = nextRel(c, s); if (i < s->n && c->now + c->left[i] < nr) nr = c->now + c->left[i]; return nr; }   // end of the running job or next release
static int advance(Core *c, const Set *s, i64 to) {                         // to must not lie behind the next event; returns 1 when a job ends
  const int i = top(c, s); int e = 0;
  if (i < s->n) { const i64 d = to - c->now; c->left[i] -= d; c->work += d; if (c->left[i] <= 0) { c->jobs++; if (to > relT(c, s, i, c->done[i]) + s->t[i].D) c->miss++; c->done[i]++; c->left[i] = jobC(c, &s->t[i]); e = 1; } }
  c->now = to; releases(c, s, to, 0); return e;
}
static int runTo(Core **c, const Set *s, int nc, i64 end, int stopAtDone, int untilIdle0) {   // all cores together; untilIdle0: returns when core 0 has no job
  while (c[0]->now < end) {
    if (untilIdle0 && top(c[1], &s[1]) == s[1].n) return 2;
    i64 e = end; for (int k = 0; k < nc; k++) { const i64 x = nextEvent(c[k], &s[k]); if (x < e) e = x; }
    int d = 0; for (int k = 0; k < nc; k++) d |= advance(c[k], &s[k], e);
    if (d && stopAtDone) return 1;
  }
  return 0;
}
static inline void stall(Core **c, const Set *s, int nc, i64 len) { for (int k = 0; k < nc; k++) { c[k]->now += len; releases(c[k], &s[k], c[k]->now, Jreal); } }
static i64 slack1(const Core *c, const Set *s) {
  i64 best = INT64_MAX, next[MAXN], pend[MAXN], due[MAXN];
  for (int i = 0; i < s->n; i++) {
    const i64 T = s->t[i].T, D = s->t[i].D;
    if (s->t[i].sp) { pend[i] = c->rel[i] - c->done[i]; const i64 last = c->rel[i] ? relT(c, s, i, c->rel[i] - 1) : -4 * T; next[i] = last + T > c->now ? last + T : c->now; due[i] = pend[i] > 0 ? relT(c, s, i, c->done[i]) + D : next[i] + D; }
    else { const i64 rn = c->now / T + 1; pend[i] = rn > c->done[i] ? rn - c->done[i] : 0; next[i] = (rn > c->done[i] ? rn : c->done[i]) * T; due[i] = pend[i] > 0 ? c->done[i] * T + D : next[i] + D; }
  }
  for (int i = 0; i < s->n; i++) { i64 w = (pend[i] > 0 ? pend[i] : 1) * s->t[i].B; for (int j = 0; j < i; j++) { w += pend[j] * s->t[j].B; if (due[i] + Jgate > next[j]) w += ((due[i] + Jgate - next[j] - 1) / s->t[j].T + 1) * s->t[j].B; } i64 x = due[i] - c->now - w; if (x < best) best = x; }
  return best;
}
static int idle1(const Core *c, const Set *s) { return top(c, s) == s->n; }
static int noneOpen(const Core *c, const Set *s) { for (int i = 0; i < s->n; i++) if (s->t[i].sp ? c->rel[i] > c->done[i] : c->now / s->t[i].T + 1 > c->done[i]) return 0; return 1; }
static i64 gap1(const Core *c, const Set *s) {                               // time until the next job can come, 0 when a job is open
  if (!idle1(c, s)) return 0; i64 m = INT64_MAX;
  for (int i = 0; i < s->n; i++) { i64 r; if (s->t[i].sp) { const i64 last = c->rel[i] ? relT(c, s, i, c->rel[i] - 1) : -4 * s->t[i].T; r = last + s->t[i].T > c->now ? last + s->t[i].T : c->now; } else r = (c->now / s->t[i].T + 1) * s->t[i].T; if (r < m) m = r; }
  return m - c->now;
}
static i64 nextIn(const Core *c, const Set *s) {                             // time until the next job can come, also with a job that has started early
  i64 m = INT64_MAX;
  for (int i = 0; i < s->n; i++) { i64 r; if (s->t[i].sp) { const i64 last = c->rel[i] ? relT(c, s, i, c->rel[i] - 1) : -4 * s->t[i].T; r = last + s->t[i].T > c->now ? last + s->t[i].T : c->now; } else { const i64 rn = c->now / s->t[i].T + 1; r = (rn > c->done[i] ? rn : c->done[i]) * s->t[i].T; } if (r < m) m = r; }
  return m - c->now;
}
static int schedulable(const Set *s) { for (int i = 0; i < s->n; i++) { i64 R = s->t[i].B, p = 0; while (R != p && R <= s->t[i].D) { p = R; R = s->t[i].B; for (int j = 0; j < i; j++) R += (p + Jgate + s->t[j].T - 1) / s->t[j].T * s->t[j].B; } if (R > s->t[i].D) return 0; } return 1; }
typedef struct { i64 E0, lost, lat, page, wbase, delta, d0, tail, emin, susp, emax, wbB, pgB, decide; int adversarial; } Chip;
#define NB 4096
typedef struct { i64 bytes, pieces, stallT, maxwait; int nb; i64 bt[NB], bm[NB], bF[NB]; } Flash;   // b: time, pieces and stall time at the end of each sector
static i64 sigma(const Set *s, int lambda);
static i64 tolerance(const Set *s) {                                         // blocking tolerance: the longest block that every task can bear when all jobs are released right after its start
  i64 best = INT64_MAX;
  for (int i = 0; i < s->n; i++) { const i64 D = s->t[i].D; i64 m = INT64_MIN;
    for (int q = -1; q < i; q++) for (i64 k = 1;; k++) { i64 t = q < 0 ? D : k * s->t[q].T - Jgate; if (q >= 0 && t > D) break; if (t > 0) { i64 v = t - s->t[i].B; for (int j = 0; j < i; j++) v -= (t + Jgate + s->t[j].T - 1) / s->t[j].T * s->t[j].B; if (v > m) m = v; } if (q < 0) break; }
    if (m < best) best = m; }
  return best;
}
static i64 slackX(const Core *c, const Set *s) {                             // exact slack: for every task the best instant up to its open deadline
  i64 best = INT64_MAX, next[MAXN], pend[MAXN], due[MAXN];
  for (int i = 0; i < s->n; i++) {
    const i64 T = s->t[i].T, D = s->t[i].D;
    if (s->t[i].sp) { pend[i] = c->rel[i] - c->done[i]; const i64 last = c->rel[i] ? relT(c, s, i, c->rel[i] - 1) : -4 * T; next[i] = last + T > c->now ? last + T : c->now; due[i] = pend[i] > 0 ? relT(c, s, i, c->done[i]) + D : next[i] + D; }
    else { const i64 rn = c->now / T + 1; pend[i] = rn > c->done[i] ? rn - c->done[i] : 0; next[i] = (rn > c->done[i] ? rn : c->done[i]) * T; due[i] = pend[i] > 0 ? c->done[i] * T + D : next[i] + D; }
  }
  for (int i = 0; i < s->n; i++) { i64 m = INT64_MIN;
    for (int q = -2; q < i; q++) for (i64 k = 0;; k++) { i64 t = q == -2 ? due[i] : q == -1 ? (pend[i] > 0 ? due[i] : next[i]) : next[q] + k * s->t[q].T - Jgate; if (q >= 0 && t > due[i]) break;
      if (t > c->now) { i64 w = pend[i] > 0 ? pend[i] * s->t[i].B : t > next[i] ? s->t[i].B : 0; for (int j = 0; j < i; j++) { w += pend[j] * s->t[j].B; if (t + Jgate > next[j]) w += ((t + Jgate - next[j] - 1) / s->t[j].T + 1) * s->t[j].B; } const i64 v = t - c->now - w; if (v > m) m = v; } if (q < 0) break; }
    if (m < best) best = m; }
  return best;
}
static int fitsServer(const Set *s, i64 e, i64 P) { for (int i = 0; i < s->n; i++) { i64 R = s->t[i].B + e, p = 0; while (R != p && R <= s->t[i].D) { p = R; R = s->t[i].B + (p + P - 1) / P * e; for (int j = 0; j < i; j++) R += (p + Jgate + s->t[j].T - 1) / s->t[j].T * s->t[j].B; } if (R > s->t[i].D) return 0; } return 1; }
static int fitsAll(const Set *s, int nc, i64 e, i64 P) { for (int k = 0; k < nc; k++) if (!fitsServer(&s[k], e, P)) return 0; return 1; }
static int serverDim(const Set *s, int nc, const Chip *h, i64 *e, i64 *P) {
  double best = 1e30; const i64 lo0 = h->emin + h->susp > h->wbB + h->pgB ? h->emin + h->susp : h->wbB + h->pgB; *e = *P = 0;
  for (double x = lo0; x < h->emax + h->susp; x *= 1.05) { const i64 q = (i64)x, b = q + h->delta; if (!fitsAll(s, nc, b, 1000000000)) break;
    i64 lo = b, hi = 10000000; if (!fitsAll(s, nc, b, hi)) continue; while (hi - lo > 1) { const i64 m = (lo + hi) / 2; if (fitsAll(s, nc, b, m)) hi = m; else lo = m; } if (fitsAll(s, nc, b, lo)) hi = lo;
    const i64 pg = (q - h->wbB) / h->pgB; const double t = (ceil((double)h->E0 / (double)(q - h->susp + h->lat - h->lost)) + ceil(16.0 / (double)(pg > 16 ? 16 : pg))) * (double)hi; if (t < best) { best = t; *e = q; *P = hi; } }
  return *e > 0;
}
static void flashRun(Core **c, const Set *s, int nc, const Chip *h, int mode, i64 end, Flash *f, uint64_t *rng) {   // endless flash work: erase a sector, write its 16 pages
  memset(f, 0, offsetof(Flash, bt)); i64 se = 0, sP = 0, ls = -1000000000; if (mode == SERVER && !serverDim(s, nc, h, &se, &sP)) { runTo(c, s, nc, end, 0, 0); return; }
  i64 since = c[0]->now, r = h->E0; int pages = 0; i64 sg = INT64_MAX; if (mode == BLOCK || mode == BLOCKS || mode == GAPTOL) for (int k = 0; k < nc; k++) { const i64 x = mode != BLOCKS ? tolerance(&s[k]) : sigma(&s[k], 0); if (x < sg) sg = x; }
  while (c[0]->now < end) {
    if (r <= 0 && pages == 0) { if (f->nb < NB) { f->bt[f->nb] = c[0]->now; f->bm[f->nb] = f->pieces; f->bF[f->nb++] = f->stallT; } r = (i64)(h->E0 * (0.8 + 0.4 * uf(rng))); }
    if (nc == 2 && mode != NATIVE && !idle1(c[1], &s[1])) { runTo(c, s, nc, end, 0, 1); if (c[0]->now >= end) break; }     // the caller runs on core 0 below the tasks of this core
    const int er = r > 0; i64 need, want, a; const i64 now = c[0]->now;
    if (er) { need = mode == WHOLE ? h->emax : h->emin + h->susp; want = h->emax + h->susp; } else { need = h->wbB + h->pgB; want = h->wbB + pages * h->pgB; }
    if (mode == NATIVE) a = want; else if (mode == FIXED) a = want < 1000 ? want : 1000;
    else if (mode == SERVER) { if (now < ls + sP) { runTo(c, s, nc, ls + sP < end ? ls + sP : end, 0, 0); if (c[0]->now >= end) break; if (nc == 2 && !idle1(c[1], &s[1])) continue; } a = want < se ? want : se; ls = c[0]->now; }
    else { a = INT64_MAX; for (int k = 0; k < nc; k++) { const i64 x = mode == GAP ? gap1(c[k], &s[k]) : mode == BLOCK || mode == BLOCKS ? (gap1(c[k], &s[k]) > 0 || noneOpen(c[k], &s[k]) ? sg : 0) : mode == GAPTOL ? (noneOpen(c[k], &s[k]) ? nextIn(c[k], &s[k]) + sg : 0) : mode == EXACT ? slackX(c[k], &s[k]) : slack1(c[k], &s[k]); if (x < a) a = x; } a -= h->delta; if (a < need) a = 0; if (a > want) a = want; }
    if (a > 0 && c[0]->now - since > f->maxwait) f->maxwait = c[0]->now - since;
    if (a <= 0) { i64 tick = (c[0]->now / 1000 + 1) * 1000; runTo(c, s, nc, tick < end ? tick : end, 1, 0); if (h->decide) runTo(c, s, nc, c[0]->now + h->decide, 0, 0); continue; }
    i64 hold;
    if (er) { if (mode == NATIVE || mode == WHOLE) { hold = r; r = 0; } else { const i64 len = a - h->susp; if (r <= len) { hold = r; r = 0; } else { hold = len + h->lat; r -= len + h->lat - h->lost; if (r < 1) r = 1; } } if (h->adversarial && mode >= SLICED) hold = a; if (r == 0) pages = 16; }
    else { i64 k = (a - h->wbB) / h->pgB; if (k > pages) k = pages; if (k < 1) k = 1; hold = k * h->page + h->wbase; if (h->adversarial) hold = h->wbB + k * h->pgB; pages -= k; f->bytes += k * 256; }
    if (h->adversarial) { stall(c, s, nc, h->delta + hold); f->stallT += h->delta + hold; }
    else { runTo(c, s, nc, c[0]->now + h->d0, 0, 0); stall(c, s, nc, hold); f->stallT += hold + h->d0 + h->tail; runTo(c, s, nc, c[0]->now + h->tail, 0, 0); }
    f->pieces++; if (mode == FIXED) runTo(c, s, nc, (c[0]->now / 1000 + 1) * 1000, 0, 0);
    since = c[0]->now;
  }
  if (c[0]->now - since > f->maxwait) f->maxwait = c[0]->now - since;
}
/* ---- the bounds ---- */
static i64 hval(const Set *s, int i, i64 y, int right) { i64 v = y - s->t[i].B; for (int j = 0; j < i; j++) v -= (right ? (y + Jgate) / s->t[j].T + 1 : (y + Jgate + s->t[j].T - 1) / s->t[j].T) * s->t[j].B; return v; }
static i64 sigmaT(const Set *s, int i) { i64 b = INT64_MAX; const i64 D = s->t[i].D, up = D + s->t[i].T + Jgate; i64 v = hval(s, i, D, 0); if (v < b) b = v; for (int j = 0; j < i; j++) for (i64 k = (D + Jgate) / s->t[j].T; k * s->t[j].T - Jgate <= up; k++) { const i64 y = k * s->t[j].T - Jgate; if (y >= D) { v = hval(s, i, y, 1); if (v < b) b = v; } } return b; }
static i64 sigma(const Set *s, int lambda) { i64 b = INT64_MAX, sum = 0; for (int i = 0; i < s->n; i++) { sum += s->t[i].B; const i64 v = sigmaT(s, i) - (lambda ? sum : 0); if (v < b) b = v; } return b; }
static i64 finish(const Set *s, int nc, i64 F) {                             // smallest X with X = F + sum of ceil((X + J + D) / T) C over all tasks
  i64 X = F > 0 ? F : 1; for (int q = 0; q < 2000000; q++) { i64 x = F; for (int k = 0; k < nc; k++) for (int i = 0; i < s[k].n; i++) x += (X + Jgate + s[k].t[i].D + s[k].t[i].T - 1) / s[k].t[i].T * s[k].t[i].B; if (x <= X) return X; X = x; if (X > 4000000000ll) break; } return -1;
}
// Measured model of the two flash chips, in us: median erase time of a 4 KB sector, progress lost per slice, time from the suspend command to a readable chip,
// time per page and fixed time of a write, start delay delta, real start delay, time after a piece, shortest slice, bound for suspending, bound of an erase in one piece,
// fixed part and part per page of the bound for a write, time of one decision, 1 = every piece takes its longest allowed length.
static const Chip S3 = {23700, 70, 28, 341, 36, 100, 53, 13, 300, 100, 50000, 60, 343, 12, 0}, E32 = {25300, 50, 32, 615, 47, 100, 66, 15, 300, 100, 40000, 70, 625, 15, 0};
static int gen(Set *s, uint64_t *r, int nmin, int nmax, double Umax, double Tmin, double Tmax, int dvar, double psp) {
  s->n = nmin + (int)(uf(r) * (nmax - nmin + 1)); double U = 0.05 + (Umax - 0.05) * uf(r), left = U; s->U = 0;
  for (int i = 0; i < s->n; i++) s->t[i].T = (i64)(exp(log(Tmin) + (log(Tmax) - log(Tmin)) * uf(r)) * 1000);
  for (int i = 0; i < s->n; i++) { double nx = i == s->n - 1 ? 0 : left * pow(uf(r), 1.0 / (s->n - 1 - i)); i64 C = (i64)((left - nx) * s->t[i].T); left = nx; if (C < 10) C = 10; s->t[i].C = C; s->t[i].B = C; s->U += (double)C / s->t[i].T; s->t[i].D = dvar ? C + (i64)((s->t[i].T - C) * (0.5 + 0.5 * uf(r))) : s->t[i].T; s->t[i].sp = uf(r) < psp; }
  for (int a = 1; a < s->n; a++) for (int b = a; b > 0 && s->t[b].D < s->t[b - 1].D; b--) { Task x = s->t[b]; s->t[b] = s->t[b - 1]; s->t[b - 1] = x; }
  return schedulable(s);
}
static Core A, B; static Flash f; static int dumpR = 0;   // DUMP=1: prints time and bound of some requests
int main(int argc, char **argv) {
  const char *what = argv[1]; if (getenv("JR")) Jreal = atol(getenv("JR")); if (getenv("JG")) Jgate = atol(getenv("JG")); if (getenv("DUMP")) dumpR = 1; Set s[2]; Core *c[2] = {&A, &B};
  const long N = atol(argv[2]); const Chip base = argv[3][0] == 's' ? S3 : E32; const double psp = atof(argv[4]); const int nc = argc > 5 ? atoi(argv[5]) : 1; Chip h = base; if (getenv("E0")) h.E0 = atol(getenv("E0")); const i64 dur = getenv("DUR") ? atol(getenv("DUR")) : 4000000;
  const i64 e = h.emin + h.susp > h.wbB + h.pgB ? h.emin + h.susp : h.wbB + h.pgB;
  if (!strcmp(what, "check")) {                                              // both theorems with the longest allowed pieces; a line per run
    h.adversarial = 1; i64 jobs = 0, miss = 0, runs = 0, cond = 0, noprog = 0, noprogC = 0, waitBad = 0, reqBad = 0, reqs = 0, badRuns = 0; double wr = 0, rr = 0; FILE *o = argc > 6 ? fopen(argv[6], "w") : NULL;
    for (int dv = 0; dv < 2; dv++) for (int fr = 0; fr < 2; fr++) for (int ta = 0; ta < (psp > 0 ? 2 : 1); ta++) { uint64_t q = 9000 + dv * 4 + fr * 2 + ta + nc * 100 + (uint64_t)(psp * 10); for (long k = 0; k < N;) {
      int ok = 1; for (int x = 0; x < nc; x++) ok &= gen(&s[x], &q, nc == 2 ? 1 : 2, nc == 2 ? 4 : 8, nc == 2 ? 0.8 : 0.95, 1, 200, dv, psp); if (!ok) continue; k++;
      for (int x = 0; x < nc; x++) coreInit(c[x], &s[x], fr, k * 2 + x, ta);
      flashRun(c, s, nc, &h, getenv("MODE") ? atoi(getenv("MODE")) : SLICED, 3000000, &f, &q); runs++; const i64 miss0 = miss; for (int x = 0; x < nc; x++) { jobs += c[x]->jobs; miss += c[x]->miss; } badRuns += miss > miss0;
      const i64 sg = nc == 2 ? (sigma(&s[1], 0) < sigma(&s[0], 1) ? sigma(&s[1], 0) : sigma(&s[0], 1)) : sigma(&s[0], 0); const int cd = h.delta + h.decide + e <= sg; noprog += f.bytes == 0;
      double U = 0; for (int x = 0; x < nc; x++) U += s[x].U; const i64 L = finish(s, nc, h.decide); double mr = 0;
      if (cd && L > 0) { cond++; noprogC += f.bytes == 0; const double w = (double)f.maxwait / L; if (w > wr) wr = w; if (f.maxwait > L) waitBad++;
        for (int z = 0; z < 24 && f.nb > 0; z++) { const int b = z < 8 ? f.nb - 1 - z : (int)(uf(&q) * f.nb), a = z < 8 ? -1 : (int)(uf(&q) * (b + 1)) - 1; if (b < 0) break; const i64 t0 = a < 0 ? 0 : f.bt[a], m0 = a < 0 ? 0 : f.bm[a], F0 = a < 0 ? 0 : f.bF[a]; const i64 X = finish(s, nc, f.bF[b] - F0 + (f.bm[b] - m0) * h.decide); reqs++; if (X > 0) { const double r = (double)(f.bt[b] - t0) / X; if (r > mr) mr = r; if (f.bt[b] - t0 > X) reqBad++; if (dumpR && z == 0) printf("pt,%lld,%lld\n", (long long)(f.bt[b] - t0), (long long)X); if (dumpR && z > 15) printf("pt,%lld,%lld\n", (long long)(f.bt[b] - t0), (long long)X); } }
        if (mr > rr) rr = mr; }
      if (o) fprintf(o, "%d,%d,%d,%d,%.4f,%lld,%d,%lld,%lld,%.4f,%lld,%lld,%d\n", dv, fr, ta, s[0].n + (nc == 2 ? s[1].n : 0), U, (long long)sg, cd, (long long)L, (long long)f.maxwait, mr, (long long)f.bytes, (long long)f.pieces, f.nb);
    } }
    printf("check cores %d chip %s sporadic %.1f JR %lld JG %lld: mode %s runs %lld jobs %lld missed %lld in %lld runs | condition holds %lld, no progress %lld (of all %lld), wait above bound %lld, longest wait/bound %.4f | requests %lld, above bound %lld, longest time/bound %.4f\n", nc, argv[3], psp, (long long)Jreal, (long long)Jgate, getenv("MODE") ? getenv("MODE") : "3", (long long)runs, (long long)jobs, (long long)miss, (long long)badRuns, (long long)cond, (long long)noprogC, (long long)noprog, (long long)waitBad, wr, (long long)reqs, (long long)reqBad, rr);
  } else if (!strcmp(what, "speed")) {                                       // speed of the methods with the measured chip
    for (long k = 0; k < N;) { static uint64_t r = 12345; int ok = 1; for (int x = 0; x < nc; x++) ok &= gen(&s[x], &r, nc == 2 ? 1 : 2, nc == 2 ? 4 : 6, nc == 2 ? 0.8 : 0.95, 1, 200, 0, psp); if (!ok) continue; k++; int ns = 0; for (int i = 0; i < s[0].n; i++) ns += s[0].t[i].sp;
      for (int m = SLICED; m <= GAPTOL; m += m == SLICED ? 2 : 1) { uint64_t q = k; for (int x = 0; x < nc; x++) coreInit(c[x], &s[x], 0, k * 2 + x, 0); flashRun(c, s, nc, &h, m, 3000000, &f, &q); i64 ms = 0, jb = 0; for (int x = 0; x < nc; x++) { ms += c[x]->miss; jb += c[x]->jobs; } printf("speed,%ld,%d,%d,%.4f,%lld,%d,%lld,%lld,%lld\n", k, s[0].n, ns, s[0].U, (long long)s[0].t[0].T, m, (long long)jb, (long long)ms, (long long)f.bytes); } }
  }
  if (!strcmp(what, "sets")) {                                               // task sets of the boards from a file: id n (T C B)*
    FILE *in = fopen(argv[6], "r"); int id, n; while (fscanf(in, "%d %d", &id, &n) == 2) { s[0].n = n; s[0].U = 0; for (int i = 0; i < n; i++) { long long T, C, Bd; if (fscanf(in, "%lld %lld %lld", &T, &C, &Bd) != 3) return 1; s[0].t[i] = (Task){T, T, C, Bd, 0}; s[0].U += (double)C / T; }
      for (int m = SLICED; m <= GAPTOL; m += m == SLICED ? 2 : 1) { uint64_t q = id; coreInit(c[0], &s[0], 0, id, 0); flashRun(c, s, 1, &h, m, dur, &f, &q); printf("speed,%d,%d,0,%.4f,%lld,%d,%lld,%lld,%lld\n", id, n, s[0].U, (long long)s[0].t[0].T, m, (long long)c[0]->jobs, (long long)c[0]->miss, (long long)f.bytes); } }
  }
  return 0;
}
