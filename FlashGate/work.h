// The jobs that run on core 1.
#pragma once
#include <Arduino.h>
#include "mlp_model.h"
#include "cnn_model.h"

/* ---- digits, 8x8, fully connected ---- */
static int8_t mh1[128], mh2[64];
static int IRAM_ATTR __attribute__((noinline)) mlp(const int8_t *x) {
  for (int j = 0; j < 128; j++) { int32_t s = NN_B1[j]; for (int i = 0; i < 64; i++) s += (int32_t)NN_W1[j * 64 + i] * x[i]; s = (s * NN_M1 + (1 << (NN_S1 - 1))) >> NN_S1; mh1[j] = s < 0 ? 0 : (s > 127 ? 127 : s); }
  for (int j = 0; j < 64; j++) { int32_t s = NN_B2[j]; for (int i = 0; i < 128; i++) s += (int32_t)NN_W2[j * 128 + i] * mh1[i]; s = (s * NN_M2 + (1 << (NN_S2 - 1))) >> NN_S2; mh2[j] = s < 0 ? 0 : (s > 127 ? 127 : s); }
  int best = 0; int32_t top = INT32_MIN;
  for (int j = 0; j < 10; j++) { int32_t s = NN_B3[j]; for (int i = 0; i < 64; i++) s += (int32_t)NN_W3[j * 64 + i] * mh2[i]; if (s > top) { top = s; best = j; } }
  return best;
}
/* ---- digits, 28x28, convolutional; weights in flash (read through the cache) or in RAM ---- */
struct CnnW { const int8_t *c1, *c2, *c3, *f1, *f2; const int32_t *b1, *b2, *b3, *bf1, *bf2; };
static const CnnW cnnFlash = {CN_W_c1, CN_W_c2, CN_W_c3, CN_W_f1, CN_W_f2, CN_B_c1, CN_B_c2, CN_B_c3, CN_B_f1, CN_B_f2};
static CnnW cnnRam; static bool cnnRamOk = false;
static int8_t ca1[8 * 196], ca2[16 * 49], ca3[32 * 16], ca4[64], cimg[784];
static void IRAM_ATTR __attribute__((noinline)) conv(const int8_t *x, int ci, int n, const int8_t *w, const int32_t *b, int co, int32_t M, int S, int8_t *out) {
  const int m = (n + 1) / 2;
  for (int o = 0; o < co; o++) for (int r = 0; r < m; r++) for (int c = 0; c < m; c++) {
    int32_t s = b[o]; const int r0 = 2 * r - 1, c0 = 2 * c - 1;
    const int ka = r0 < 0 ? 1 : 0, kb = r0 + 2 >= n ? 1 : 2, la = c0 < 0 ? 1 : 0, lb = c0 + 2 >= n ? 1 : 2;
    for (int i = 0; i < ci; i++) { const int8_t *ww = w + (o * ci + i) * 9, *xx = x + i * n * n; for (int k = ka; k <= kb; k++) for (int l = la; l <= lb; l++) s += (int32_t)ww[k * 3 + l] * xx[(r0 + k) * n + c0 + l]; }
    s = (s * M + (1 << (S - 1))) >> S; out[(o * m + r) * m + c] = s < 0 ? 0 : (s > 127 ? 127 : s);
  }
}
static int IRAM_ATTR __attribute__((noinline)) cnn(const int8_t *x, const CnnW &w) {
  conv(x, 1, 28, w.c1, w.b1, 8, CN_M_c1, CN_S_c1, ca1); conv(ca1, 8, 14, w.c2, w.b2, 16, CN_M_c2, CN_S_c2, ca2); conv(ca2, 16, 7, w.c3, w.b3, 32, CN_M_c3, CN_S_c3, ca3);
  for (int j = 0; j < 64; j++) { int32_t s = w.bf1[j]; const int8_t *ww = w.f1 + j * 512; for (int i = 0; i < 512; i++) s += (int32_t)ww[i] * ca3[i]; s = (s * CN_M_f1 + (1 << (CN_S_f1 - 1))) >> CN_S_f1; ca4[j] = s < 0 ? 0 : (s > 127 ? 127 : s); }
  int best = 0; int32_t top = INT32_MIN;
  for (int j = 0; j < 10; j++) { int32_t s = w.bf2[j]; for (int i = 0; i < 64; i++) s += (int32_t)w.f2[j * 64 + i] * ca4[i]; if (s > top) { top = s; best = j; } }
  return best;
}
// The same weights once more through a mapping of the flash, as a program reads a model that lies in a partition of its own.
static CnnW cnnMap; static bool cnnMapOk = false;
template <class T> static const T *ramCopy(const T *p, size_t n) { T *q = (T *)heap_caps_malloc(n * sizeof(T), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT); if (q) memcpy(q, p, n * sizeof(T)); return q; }
static bool cnnToRam() {
  if (cnnRamOk) return true;
  cnnRam = {ramCopy(CN_W_c1, sizeof CN_W_c1), ramCopy(CN_W_c2, sizeof CN_W_c2), ramCopy(CN_W_c3, sizeof CN_W_c3), ramCopy(CN_W_f1, sizeof CN_W_f1), ramCopy(CN_W_f2, sizeof CN_W_f2),
            ramCopy(CN_B_c1, 8), ramCopy(CN_B_c2, 16), ramCopy(CN_B_c3, 32), ramCopy(CN_B_f1, 64), ramCopy(CN_B_f2, 10)};
  return cnnRamOk = cnnRam.c1 && cnnRam.c2 && cnnRam.c3 && cnnRam.f1 && cnnRam.f2 && cnnRam.b1 && cnnRam.b2 && cnnRam.b3 && cnnRam.bf1 && cnnRam.bf2;
}
/* ---- control of a simulated inverted pendulum; the plant follows the real clock ---- */
struct Pend { float th, om, u; int64_t t; double sq, tt; float mx; uint32_t falls, seed; float dist; int64_t distNext; };
static Pend pen; static float pG = 65.4f, pK1 = 465.4f, pK2 = 28.0f, pMax = 150.0f;   // gravity / length in 1/s2, gains, limit
static void pendLength(float cm) { pG = 981.0f / cm; const float wn = 2.5f * sqrtf(pG); pK1 = pG + wn * wn; pK2 = 1.4f * wn; pMax = 2.3f * pG; }
static void pendReset(int64_t now) { memset(&pen, 0, sizeof pen); pen.th = 0.02f; pen.t = now; pen.seed = 12345; pen.distNext = now; }
static void pendClear() { pen.sq = 0; pen.tt = 0; pen.mx = 0; pen.falls = 0; }
static void IRAM_ATTR __attribute__((noinline)) pendJob(int64_t now) {
  const float G = pG;
  while (pen.t < now) {
    if (pen.t >= pen.distNext) { pen.seed = pen.seed * 1664525u + 1013904223u; pen.dist = ((int32_t)(pen.seed >> 8) % 2001 - 1000) * 0.0003f * G; pen.distNext += 50000; }   // new push of up to 0.3 G every 50 ms
    int64_t left = now - pen.t; const float h = (left > 500 ? 500 : (int)left) * 1e-6f;
    const float a = pen.u + pen.dist;
    const float k1 = G * sinf(pen.th) + a, o1 = pen.om + 0.5f * h * k1, k2 = G * sinf(pen.th + 0.5f * h * pen.om) + a;   // midpoint rule
    pen.th += h * o1; pen.om += h * k2;
    pen.sq += (double)pen.th * pen.th * h; pen.tt += h;
    const float m = fabsf(pen.th); if (m > pen.mx) pen.mx = m;
    if (m > 0.6f) { pen.falls++; pen.th = 0.02f; pen.om = 0; }
    pen.t += left > 500 ? 500 : left;
  }
  float u = -(pK1 * pen.th + pK2 * pen.om); pen.u = u > pMax ? pMax : (u < -pMax ? -pMax : u);
}
/* ---- pure computing time ---- */
static float spinPerUs = 0;
static uint32_t IRAM_ATTR __attribute__((noinline)) spin(uint32_t n) { volatile uint32_t x = 0; uint32_t a = 1; for (uint32_t i = 0; i < n; i++) a = a * 1664525u + 1013904223u; x = a; return x; }
/* ---- shared types ---- */
struct Rt {
  char kind; uint32_t T, D, C, arg;                                      // C: spin length for 'S'
  uint8_t c0, lead, sp;                                                   // c0: runs on core 0; lead: first periodic task of its core; sp: sporadic, its jobs arrive at irregular times
  uint32_t jobs, miss, worst, cmax, run, maxRun, early, wrong; uint64_t sum; uint16_t hist[67];
};
enum Op { O_READ, O_WRITE, O_ERASE, O_ERASEB, O_BLOCK, O_NVS, O_LFS };
