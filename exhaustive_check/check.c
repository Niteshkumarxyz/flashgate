// Exhaustive check of the two theorems on small task sets in integer time: all reachable states are visited.
// Every choice that the model leaves open is tried: phases, early starts (0..J), run times (1..C), arrivals of sporadic jobs (>= T apart),
// moment of the test, length of a piece, start and end of the stall inside its limits.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#define MX 4
typedef unsigned long long u64;
typedef struct { int T, D, C, sp, core; } Task;                 // sp: sporadic
static Task K[MX]; static int n, J, dlt, eps, emin, mode, Jg, over;   // mode 1: Theorem 1, 2: Theorem 2 and its two core form; Jg: J that the gate assumes; over: pieces longer than allowed (mutation)
typedef struct { signed char u[MX], x[MX], r[MX]; signed char dl, en, tt, idl, ph; short w; } St;   // u: time to the nominal release of the first unfinished job (sporadic, not arrived: earliest arrival)
static int Lb, two, n0;

static int ceildiv(int a, int b) { return a <= 0 ? 0 : (a + b - 1) / b; }
static int slack(const St *s) {
  int best = 1000;
  for (int i = 0; i < n; i++) {
    int p = K[i].sp ? s->r[i] : s->u[i] <= 0; int d = s->u[i] + K[i].D; int w = K[i].C; (void)p;
    for (int j = 0; j < i; j++) if (K[j].core == K[i].core) {
      int pj = K[j].sp ? s->r[j] : s->u[j] <= 0; int nx = pj ? s->u[j] + K[j].T : s->u[j]; if (K[j].sp && nx < 0) nx = 0;
      w += (pj + ceildiv(d + Jg - nx, K[j].T)) * K[j].C;
    }
    if (d - w < best) best = d - w;
  }
  return best;
}
static int resp(int i) { int R = K[i].C, p = 0; while (R != p && R <= K[i].D) { p = R; R = K[i].C; for (int j = 0; j < i; j++) if (K[j].core == K[i].core) R += ceildiv(p + J, K[j].T) * K[j].C; } return R; }
static int sigmaOf(int i) {                                       // inf over y >= D of y - C - sum of ceil((y+J)/T) C; behind the jumps the value is reached at integer y as well
  int best = 1000; int lim = K[i].D; for (int j = 0; j < i; j++) lim += K[j].T * 1; lim = lim * 6 + 60;
  for (int y = K[i].D; y <= lim; y++) { int v = y - K[i].C; for (int j = 0; j < i; j++) if (K[j].core == K[i].core) v -= ceildiv(y + J, K[j].T) * K[j].C; if (v < best) best = v; }
  return best;
}
static int Lof(int core) { double U = 0; for (int i = 0; i < n; i++) if (K[i].core == core) U += (double)K[i].C / K[i].T; if (U > 0.999) return -1; int L = 1, p = 0; while (L != p) { p = L; L = 0; for (int i = 0; i < n; i++) if (K[i].core == core) L += ceildiv(p + J + K[i].D, K[i].T) * K[i].C; if (L > 100000) return -1; if (L == 0) return 0; } return L; }

static int Xall() { double U = 0; for (int i = 0; i < n; i++) U += (double)K[i].C / K[i].T; if (U > 0.999) return -1; int L = eps + 1, p = 0; while (L != p) { p = L; L = eps; for (int i = 0; i < n; i++) L += ceildiv(p + J + K[i].D, K[i].T) * K[i].C; if (L > 100000) return -1; } return L; }
/* ---- visited states ---- */
static u64 *tab; static u64 cap = 1ull << 16, cnt; static St *stk; static u64 stkCap = 1 << 16, stkN;
static u64 pack(const St *s) { u64 k = 0; for (int i = 0; i < n; i++) k = k << 10 | (u64)((s->u[i] + 16) & 63) << 4 | (u64)s->x[i] << 1 | (u64)s->r[i]; k = k << 2 | s->dl; k = k << 5 | s->en; k = k << 3 | (s->tt + 2); k = k << 2 | s->idl; k = k << 1 | s->ph; k = k << 8 | (s->w & 255); return k + 1; }
static u64 mix(u64 h) { h ^= h >> 31; h *= 0x7fb5d329728ea185ull; h ^= h >> 27; h *= 0x81dadef4bc2dd44dull; h ^= h >> 33; return h; }
static void grow() { u64 *o = tab, oc = cap; cap *= 4; tab = calloc(cap, 8); for (u64 i = 0; i < oc; i++) if (o[i]) { u64 h = mix(o[i]) & (cap - 1); while (tab[h]) h = (h + 1) & (cap - 1); tab[h] = o[i]; } free(o); }
static void push(const St *s) {
  u64 k = pack(s), h = mix(k) & (cap - 1); while (tab[h]) { if (tab[h] == k) return; h = (h + 1) & (cap - 1); }
  tab[h] = k; if (++cnt * 2 > cap) grow();
  if (stkN == stkCap) { stkCap *= 2; stk = realloc(stk, stkCap * sizeof(St)); } stk[stkN++] = *s;
}
static int bad; static int maxW; static u64 trans;
static void stepRun(St s, int c, int runs[2], int fins[2]);

// advances one time unit after all choices at time t have been made; run[c]: task that runs on core c or -1; fin[c]: the job ends with this unit
static void advance(St s, const int *run, const int *fin) {
  trans++;
  int jobEnd = 0, end0 = 0;
  const int active = s.en > 0;
  for (int c = 0; c < (two ? 2 : 1); c++) if (run[c] >= 0) { int i = run[c]; s.x[i]++; if (fin[c]) { s.x[i] = 0; s.r[i] = 0; s.u[i] += K[i].T; jobEnd = 1; if (c == 0) end0 = 1; } }
  (void)end0;
  if (mode == 2 && !active && s.tt != -2) {                       // the flash work waits during this unit
    s.w++;
    if (!two) { if (run[0] < 0) s.idl++; }
    else { if (!s.ph) { int rdy1 = run[1] >= 0; if (!rdy1) s.ph = 1; } if (s.ph && run[0] < 0) s.idl++; }   // core 0 runs the flash work, core 1 is the other one
    if (s.idl > eps) { bad |= 4; s.idl = 3; }
  }
  for (int i = 0; i < n; i++) { if (K[i].sp && !s.r[i]) { if (s.u[i] > 0) s.u[i]--; } else s.u[i]--; }
  for (int i = 0; i < n; i++) if (K[i].sp && !s.r[i] && s.u[i] < 0) s.u[i] = 0;
  int endPiece = 0; if (active) { if (s.dl > 0) s.dl--; s.en--; if (s.en == 0) { s.dl = 0; endPiece = 1; } }
  for (int i = 0; i < n; i++) if (s.u[i] + K[i].D <= 0 && (K[i].sp ? s.r[i] : 1)) { bad |= 1; return; }   // deadline reached, job not finished
  if (mode == 2) {
    if (endPiece) { s.w = 0; s.idl = 0; s.ph = 0; s.tt = -2; }          // the next request may come at once or later, see decide()
    else if (s.en == 0 && s.tt != -2) { if (s.tt > 0 && (!two || run[0] < 0)) s.tt--; if (jobEnd && s.tt == -1) s.tt = eps; }
    if (s.en == 0) { if (s.w > maxW) maxW = s.w; if (s.w > Lb + eps) { bad |= 2; return; } }
  }
  push(&s);
}
static void execute(const St *s) {                                // choices of the run time
  int run[2] = {-1, -1};
  for (int c = 0; c < (two ? 2 : 1); c++) if (!(s->en > 0 && (s->dl == 0 || (two && c == 0)))) for (int i = 0; i < n; i++) if (K[i].core == c && s->r[i]) { run[c] = i; break; }
  int o[2]; for (int c = 0; c < 2; c++) o[c] = run[c] < 0 ? 0 : s->x[run[c]] + 1 < K[run[c]].C ? 2 : 1;   // 2: may go on or end, 1: must end
  int fin[2];
  for (int a = 0; a < (o[0] == 2 ? 2 : 1); a++) for (int b = 0; b < (o[1] == 2 ? 2 : 1); b++) { fin[0] = o[0] == 2 ? a : o[0] == 1; fin[1] = o[1] == 2 ? b : o[1] == 1; advance(*s, run, fin); }
}
static void decide(St s) {                                        // the gate at time t
  if (s.en > 0) { execute(&s); return; }
  int S = slack(&s) + over;
  if (mode == 1) {
    execute(&s);                                                  // no piece now
    for (int dl = 0; dl <= dlt; dl++) for (int en = dl + 1; en <= S; en++) { St q = s; q.dl = dl; q.en = en; execute(&q); }
    return;
  }
  if (s.tt == -2) { execute(&s); s.tt = eps; s.w = 0; s.idl = 0; s.ph = 0; }   // no request yet, or a request at this moment
  int can = 1; if (two) for (int i = 0; i < n; i++) if (K[i].core == 0 && s.r[i]) can = 0;                 // the caller has a lower priority than the tasks of its core
  if (!can) { execute(&s); return; }
  if (s.tt != 0) { execute(&s); }                                 // the test need not come now
  // the test comes now
  if (S >= dlt + emin) { for (int dl = 0; dl <= dlt; dl++) for (int en = dl + 1; en <= S; en++) { St q = s; q.tt = -1; q.dl = dl; q.en = en; q.w = 0; q.idl = 0; q.ph = 0; execute(&q); } }
  else { St q = s; q.tt = -1; execute(&q); }
}
static void ready(St s, int i) {                                  // choices of early starts and arrivals
  if (i == n) { decide(s); return; }
  if (s.r[i]) { ready(s, i + 1); return; }
  if (K[i].sp) { ready(s, i + 1); if (s.u[i] == 0) { s.r[i] = 1; ready(s, i + 1); } return; }
  if (s.u[i] <= 0) { s.r[i] = 1; ready(s, i + 1); return; }
  ready(s, i + 1); if (s.u[i] <= J) { s.r[i] = 1; ready(s, i + 1); }
}
static u64 total;
static int explore() {
  memset(tab, 0, cap * 8); cnt = 0; stkN = 0; bad = 0; maxW = 0;
  int ph[MX] = {0};
  for (;;) {
    St s; memset(&s, 0, sizeof s); for (int i = 0; i < n; i++) s.u[i] = K[i].sp ? 0 : ph[i]; s.tt = mode == 2 ? -2 : -1; push(&s);
    int i = 0; while (i < n) { if (!K[i].sp && ++ph[i] < K[i].T) break; ph[i] = 0; i++; } if (i == n) break;
  }
  while (stkN && !bad) { St s = stk[--stkN]; ready(s, 0); }
  total += cnt; return bad;
}
int main(int argc, char **argv) {
  // check <mode> <tasks> <Tmax> <J> <delta> <eps> <part> <parts> [what: 0 normal, 1 gate ignores J, 2 pieces one unit too long, 3 condition of Theorem 2 missed by one] [cores]
  mode = atoi(argv[1]); n = atoi(argv[2]); const int Tm = atoi(argv[3]); J = atoi(argv[4]); dlt = atoi(argv[5]); eps = atoi(argv[6]); const int part = atoi(argv[7]), parts = atoi(argv[8]); const int what = argc > 9 ? atoi(argv[9]) : 0; two = argc > 10 && atoi(argv[10]) > 0; n0 = two ? atoi(argv[10]) : 0; const int Tlo = argc > 11 ? atoi(argv[11]) : 2; const int maxStates = 0; (void)maxStates;
  tab = calloc(cap, 8); stk = malloc(stkCap * sizeof(St)); Jg = what == 1 ? 0 : J; over = what == 2;
  static Task all[4000]; int na = 0; for (int T = Tlo; T <= Tm; T++) for (int D = 1; D <= T; D++) for (int C = 1; C <= D; C++) all[na++] = (Task){T, D, C, 0, 0};
  u64 sets = 0, broken = 0, id = 0, applies = 0, tight = 0; double ratio = 0; int ix[MX] = {0};
  for (;;) {
    double U[2] = {0, 0};
    for (int i = 0; i < n; i++) { K[i] = all[ix[i]]; K[i].core = two && i >= n0 ? 1 : 0; U[K[i].core] += (double)K[i].C / K[i].T; }
    int ok = 1; for (int i = 0; i < n && ok; i++) if (resp(i) > K[i].D) ok = 0;
    if (ok) for (int sp = 0; sp < 1 << n; sp++) {
      for (int i = 0; i < n; i++) K[i].sp = sp >> i & 1;
      if ((int)(id++ % parts) != part) continue;
      if (mode == 2) {
        int c = 1000; for (int i = 0; i < n; i++) { int v = sigmaOf(i); if (two && K[i].core == 1) for (int j = 0; j <= i; j++) if (K[j].core == 1) v -= K[j].C; if (v < c) c = v; }   // two cores: sigma of core 0, lambda of core 1
        emin = c - dlt - (two ? 0 : eps) + (what == 3); if (emin < 1) continue;
        if (two) { Lb = Xall() - eps; if (Lb < 0 || Lb + eps > 240) continue; } else { Lb = Lof(0); if (Lb < 0 || Lb + eps > 240) continue; } applies++;
      }
      sets++; const int b = explore(); if (b) { broken++; if (what == 0) { printf("VIOLATION %d:", b); for (int i = 0; i < n; i++) printf(" (T%d D%d C%d %s core%d)", K[i].T, K[i].D, K[i].C, K[i].sp ? "sporadic" : "periodic", K[i].core); printf(" J%d delta%d eps%d emin%d bound%d maxwait%d\n", J, dlt, eps, emin, Lb + eps, maxW); fflush(stdout); if (broken > 5) return 1; } }
      if (mode == 2 && !b) { double q = (double)maxW / (Lb + eps); if (q > ratio) ratio = q; if (maxW == Lb + eps) tight++; }
    }
    int i = 0; while (i < n) { if (++ix[i] < na) break; ix[i] = 0; i++; } if (i == n) break;
  }
  printf("mode %d tasks %d Tmax %d J %d delta %d eps %d what %d tasks on core 0 %d part %d/%d: sets %llu, states %llu, transitions %llu, violated in %llu", mode, n, Tm, J, dlt, eps, what, two ? n0 : 0, part, parts, sets, total, trans, broken);
  if (mode == 2) printf(", longest wait / bound up to %.3f, bound reached in %llu", ratio, tight); printf("\n"); return 0;
}
