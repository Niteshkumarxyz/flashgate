// Flash operations and deadlines on dual-core ESP32 chips - experiment firmware 5.3
// Core 0 does the flash work, core 1 runs periodic jobs. Commands come over the serial port.
#include <Preferences.h>
#include <LittleFS.h>
#include "esp_partition.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "esp_rom_crc.h"
#include "flashgate.h"
#include "work.h"
#include "net.h"
#include "esp_cpu.h"
#include "esp_rom_sys.h"
#include "esp_system.h"
#include "esp_random.h"
#include "driver/gptimer.h"
#include "spi_flash_mmap.h"
#include "esp_ota_ops.h"

static const uint32_t SEC = 4096;
const esp_partition_t *bench;
static Preferences prefs; static File logFile; static uint8_t *wbuf, *rbuf, *wbuf2;
static TaskHandle_t hMain, hWit, hRt[FG_MAX_TASKS], hRt0[FG_MAX_TASKS];
static uint32_t nvsCtr;

/* ================= periodic jobs on core 1 ================= */
static Rt rt[FG_MAX_TASKS]; static int nRt = 0;
static volatile bool stopAll, statOn; static int64_t gT0, gT0b, statFrom; static TickType_t baseTick;
static volatile int running_; static int64_t firstStart[2][40]; static volatile uint32_t firstN[2];
static uint32_t isrT = 0, isrC = 0; static volatile int64_t isrBase; static volatile bool isrStat; static volatile int32_t isrLast; static volatile uint32_t isrServed, isrLost, isrMax, isrLate; static volatile uint64_t isrSum;   // periodic interrupt on core 1
static uint32_t *trace = NULL; static uint32_t traceMax = 0; static volatile uint32_t traceN = 0;   // start, end of the first jobs

static void IRAM_ATTR doJob(Rt &r, uint32_t k, int64_t now) {
  switch (r.kind) {
    case 'S': spin(r.arg); break;
    case 'M': for (uint32_t q = 0; q < r.arg; q++) { uint32_t t = (k * r.arg + q) % NN_NT; if (mlp(NN_TX + t * 64) != NN_TREF[t]) r.wrong++; } break;
    case 'F': case 'C': case 'G': { uint32_t t = k % CN_NT; memcpy(cimg, CN_TX + t * 784, 784); if (cnn(cimg, r.kind == 'F' ? cnnFlash : r.kind == 'G' ? cnnMap : cnnRam) != CN_TREF[t]) r.wrong++; break; }
    case 'P': pendJob(now); break;
  }
}
static bool rec = false; static volatile int32_t missLeft = -1;
static const uint32_t ARN = 64; static volatile int64_t arrQ[FG_MAX_TASKS][ARN]; static volatile uint32_t arrN[FG_MAX_TASKS];   // arrival times of the sporadic jobs
static void rtTask(void *arg) {
  const int i = (int)(intptr_t)arg;
  for (;;) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    Rt &r = rt[i]; const TickType_t per = r.T / 1000; TickType_t last = baseTick;
    if (!r.sp) vTaskDelay(baseTick - xTaskGetTickCount());               // job 0 of all periodic tasks starts at the same tick
    for (uint32_t k = 0; !stopAll; k++) {
      if (r.sp) ulTaskNotifyTake(pdFALSE, portMAX_DELAY); else if (k) vTaskDelayUntil(&last, per);
      if (stopAll) break;
      const int64_t s = esp_timer_get_time();
      doJob(r, k, s);
      const int64_t e = esp_timer_get_time();
      if (r.lead && firstN[r.c0] < 40) { firstStart[r.c0][firstN[r.c0]] = s - (int64_t)k * r.T; firstN[r.c0] = firstN[r.c0] + 1; }
      if (statOn) {
        const int64_t rel = r.sp ? arrQ[i][k % ARN] : (r.c0 ? gT0b : gT0) + (int64_t)k * r.T;
        if (rel >= statFrom) {
          int64_t q = e - rel; if (r.sp && arrN[i] - k > ARN) q = (int64_t)ARN * r.T;   // the arrival time is already overwritten: at least ARN periods late
          const uint32_t resp = q < 0 ? 0 : (uint32_t)q;
          r.jobs++; r.sum += resp; if (resp > r.worst) r.worst = resp;
          const uint32_t c = (uint32_t)(e - s); if (c > r.cmax) r.cmax = c;
          uint32_t b = (uint64_t)resp * 32 / r.D; r.hist[b > 66 ? 66 : b]++;
          if (resp > r.D) { r.miss++; r.run++; if (r.run > r.maxRun) r.maxRun = r.run; } else r.run = 0;
          if (s < rel - 20) r.early++;
          if (rec && resp > r.D && missLeft < 0) missLeft = 14;             // fault recorder: a few more jobs, then keep everything
          if (rec && missLeft > 0) { missLeft = missLeft - 1; if (!missLeft) fgLogFrozen = true; }
          if (rec ? !fgLogFrozen : traceN + 4 <= traceMax) { uint32_t n = rec ? traceN % traceMax : traceN; traceN = traceN + 4; trace[n] = i; trace[n + 1] = k; trace[n + 2] = (uint32_t)(int32_t)(s - statFrom); trace[n + 3] = (uint32_t)(int32_t)(e - statFrom); }
        }
      }
      fgJobDone(i + (isrT ? 1 : 0));
    }
    __atomic_sub_fetch(&running_, 1, __ATOMIC_SEQ_CST);
    xTaskNotifyGive(hMain);
  }
}
// Starts the tasks in rt[0..nRt). bound[i] is the execution time that the gate assumes.
#if CONFIG_IDF_TARGET_ESP32S3
#define ERASE_US 22100u                                                  // median of the time that the chip works on one 4 KB erase
#else
#define ERASE_US 25100u
#endif
static uint32_t cond = 0;
struct Rq { uint32_t kind; int32_t t; uint32_t m, F; }; static Rq *rq = NULL; static uint32_t nRq = 0; static const uint32_t RQN = 300; static bool rqOn = false;   // progress of the update: kind 0 start of a request, 1 end of a sector; time, pieces so far, their total length
static void rqNote(uint32_t kind) { if (rqOn && rq && nRq < RQN) { Rq &q = rq[nRq++]; q.kind = kind; q.t = (int32_t)(esp_timer_get_time() - statFrom); q.m = fgCnt.pieces; q.F = (uint32_t)fgCnt.sumHold; } }
static void rqUse(bool on) { rqOn = on; if (on && !rq) rq = (Rq *)heap_caps_malloc(RQN * sizeof(Rq), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT); }
static uint32_t bound[FG_MAX_TASKS];
static void evBegin(); static void evEnd();
static void rtBegin(FgMode mode) {
  FgTask ft[FG_MAX_TASKS]; const int x = isrT ? 1 : 0;
  if (x) ft[0] = {isrT, isrT - 100, isrC, 0};                            // 100 us before the next sample
  for (int i = 0; i < nRt; i++) {
    Rt &r = rt[i]; r.jobs = r.miss = r.worst = r.cmax = r.run = r.maxRun = r.early = r.wrong = 0; r.sum = 0; memset(r.hist, 0, sizeof r.hist);
    ft[i + x] = {r.T, r.D, bound[i], 0, r.c0, r.sp}; r.lead = !r.sp; for (int j = 0; j < i; j++) if (rt[j].c0 == r.c0 && !rt[j].sp) r.lead = 0;
  }
  bool has[2] = {}, use0 = false, spor = false; for (int i = 0; i < nRt; i++) { if (rt[i].sp) spor = true; else has[rt[i].c0] = true; use0 |= rt[i].c0; }
  if (use0 && !hRt0[0]) for (int i = 0; i < FG_MAX_TASKS; i++) xTaskCreatePinnedToCore(rtTask, "rt0", 4096, (void *)(intptr_t)i, 15 - i, &hRt0[i], 0);
  fgTasks(ft, nRt + x); if (mode == FG_SERVER) { uint32_t e, p; fgServer(ERASE_US, &e, &p); Serial.printf("Z,%u,%u,%u\n", (unsigned)cond, (unsigned)e, (unsigned)p); }
  { const int32_t b = fgTolerance(); if (mode == FG_TOL) Serial.printf("TOL,%u,%d\n", (unsigned)cond, (int)b); }
  fgResetCounters(); fgMode = mode; fgLogN = 0; traceN = 0;
  stopAll = false; statOn = false; firstN[0] = firstN[1] = 0; running_ = nRt; ulTaskNotifyTake(pdTRUE, 0);
  pendReset(esp_timer_get_time());
  baseTick = xTaskGetTickCount() + 20;
  for (int i = 0; i < nRt; i++) xTaskNotifyGive(rt[i].c0 ? hRt0[i] : hRt[i]);
  for (int c = 0; c < 2; c++) if (has[c]) {                              // c = 0: core 1, c = 1: core 0; each core sees the tick at its own time
    while (firstN[c] < 15) vTaskDelay(2);
    int64_t v[15]; memcpy(v, firstStart[c], sizeof v);
    for (int a = 1; a < 15; a++) for (int b = a; b > 0 && v[b] < v[b - 1]; b--) std::swap(v[b], v[b - 1]);
    (c ? gT0b : gT0) = v[7];
  }
  if (!has[0]) gT0 = has[1] ? gT0b : esp_timer_get_time();
  if (spor) evBegin();
  for (int i = 0; i < nRt; i++) if (rt[i].c0) fgOffset(i + x, (int32_t)(gT0b - gT0));
  uint32_t hyper = rt[nRt - 1].T; statFrom = gT0 + ((esp_timer_get_time() - gT0) / hyper + 1) * hyper;
  while (esp_timer_get_time() < statFrom - 1500) vTaskDelay(1);
  if (x) { fgOffset(0, (int32_t)(isrBase - gT0)); isrLast = -1; isrServed = isrLost = isrMax = isrLate = 0; isrSum = 0; isrStat = true; }
  pendClear(); fgLogZero = statFrom; statOn = true; fgStart(gT0);
}
static void rtEnd(const char *exp, const char *mode, const char *load, uint32_t durUs, uint32_t loadErr, uint32_t loadBytes) {
  const int64_t tEnd = statFrom + durUs;
  while (esp_timer_get_time() < tEnd) vTaskDelay(1);
  uint32_t dn[FG_MAX_TASKS]; for (int i = 0; i < nRt; i++) dn[i] = fgDone(i + (isrT ? 1 : 0));
  const int64_t tNow = esp_timer_get_time(); uint32_t an[FG_MAX_TASKS]; for (int i = 0; i < nRt; i++) an[i] = arrN[i];
  evEnd(); fgStop(); stopAll = true; statOn = false; for (int i = 0; i < nRt; i++) if (rt[i].sp) xTaskNotifyGive(hRt[i]);
  while (running_ > 0) ulTaskNotifyTake(pdTRUE, 50);
  fgMode = FG_NATIVE;
  for (int i = 0; i < nRt; i++) {                                        // jobs whose deadline has passed but which never ended
    Rt &r = rt[i]; const int64_t must = (tNow - (r.c0 ? gT0b : gT0) - r.D) / r.T + 1; uint32_t un = must > (int64_t)dn[i] ? (uint32_t)(must - dn[i]) : 0; if (r.sp) { un = 0; for (uint32_t k = dn[i]; k < an[i]; k++) { const int64_t a = arrQ[i][k % ARN]; un += an[i] - k > ARN || (a >= statFrom && a + r.D < tNow); } }
    uint32_t h99 = 0, c = 0; for (h99 = 0; h99 < 67; h99++) { c += r.hist[h99]; if (c * 100ull >= r.jobs * 99ull) break; }
    Serial.printf("T,%u,%s,%s,%s,%d,%c,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u\n", (unsigned)cond, exp, mode, load, i, r.kind, (unsigned)r.T, (unsigned)r.D, (unsigned)r.C, (unsigned)bound[i],
                  (unsigned)(r.jobs + un), (unsigned)(r.miss + un), (unsigned)un, (unsigned)r.worst, (unsigned)(r.jobs ? r.sum / r.jobs : 0), (unsigned)((h99 + 1) * (uint64_t)r.D / 32), (unsigned)r.cmax, (unsigned)r.maxRun, (unsigned)r.early, (unsigned)r.wrong);
  }
  FgCount c; memcpy(&c, (void *)&fgCnt, sizeof c);
  Serial.printf("S,%u,%s,%s,%s,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u\n", (unsigned)cond, exp, mode, load, (unsigned)(durUs / 1000), (unsigned)c.reads, (unsigned)c.writes, (unsigned)c.erases, (unsigned)c.slices, (unsigned)c.bytes, (unsigned)loadBytes, (unsigned)loadErr,
                (unsigned)c.refused, (unsigned)c.errors, (unsigned)c.over, (unsigned)c.maxHold, (unsigned)c.maxWait, (unsigned)c.maxDecide, (unsigned)(c.sumWait / 1000), (unsigned)(c.eraseActive / 1000));
  if (rqOn && fgCnt.pieces) { Serial.printf("SP,%u,%u,%llu,%llu\n", (unsigned)cond, (unsigned)c.pieces, (unsigned long long)c.sumHold, (unsigned long long)c.sumWait); for (uint32_t k = 0; k < nRq; k++) { Serial.printf("RQ,%u,%u,%d,%u,%u\n", (unsigned)cond, (unsigned)rq[k].kind, (int)rq[k].t, (unsigned)rq[k].m, (unsigned)rq[k].F); if (k % 60 == 59) vTaskDelay(2); } }
  if (nRt && rt[0].kind == 'P') Serial.printf("P,%u,%s,%s,%.5f,%.5f,%u,%.2f\n", (unsigned)cond, mode, load, pen.tt > 0 ? sqrt(pen.sq / pen.tt) : 0.0, pen.mx, (unsigned)pen.falls, pen.tt);
  cond++;
}
static void dumpLogs() {
  for (uint32_t i = 0; i < fgLogN; i++) { Serial.printf("F,%u,%c,%d,%u,%u\n", (unsigned)(cond - 1), fgLog[i].kind, (int)fgLog[i].t, (unsigned)fgLog[i].dur, (unsigned)fgLog[i].len); if (i % 50 == 49) vTaskDelay(2); }
  for (uint32_t i = 0; i + 3 < traceN; i += 4) { Serial.printf("J,%u,%u,%u,%d,%d\n", (unsigned)(cond - 1), (unsigned)trace[i], (unsigned)trace[i + 1], (int)trace[i + 2], (int)trace[i + 3]); if (i % 200 == 196) vTaskDelay(2); }
}

static void dumpFault() {                                                // the newest jobs and flash pieces around a missed deadline
  Serial.printf("META,fault,%u,frozen,%d\n", (unsigned)(cond - 1), (int)fgLogFrozen);
  const uint32_t nf = fgLogN < 40 ? fgLogN : 40, nj = traceN / 4 < 60 ? traceN / 4 : 60;
  for (uint32_t k = fgLogN - nf; k < fgLogN; k++) { const FgOp &o = fgLog[k % fgLogMax]; Serial.printf("FM,%u,%c,%d,%u,%u,%d,%u\n", (unsigned)(cond - 1), o.kind, (int)o.t, (unsigned)o.dur, (unsigned)o.len, (int)o.dec, (unsigned)o.got); }
  for (uint32_t k = traceN / 4 - nj; k < traceN / 4; k++) { const uint32_t *q = &trace[(k * 4) % traceMax]; Serial.printf("JM,%u,%u,%u,%d,%d\n", (unsigned)(cond - 1), (unsigned)q[0], (unsigned)q[1], (int)q[2], (int)q[3]); }
}
/* ================= execution times ================= */
static uint32_t measureC(char kind, uint32_t arg, uint32_t T, uint32_t n) {
  nRt = 1; rt[0] = {}; rt[0].kind = kind; rt[0].T = rt[0].D = T; rt[0].arg = arg; bound[0] = T / 2;
  rtBegin(FG_NATIVE); const int64_t tEnd = statFrom + (int64_t)n * T; while (esp_timer_get_time() < tEnd) vTaskDelay(2);
  fgStop(); stopAll = true; statOn = false; while (running_ > 0) ulTaskNotifyTake(pdTRUE, 50);
  return rt[0].cmax;
}
static float boundScale = 1.0f;
static uint32_t withMargin(uint32_t c) { return (uint32_t)((c + c / 20 + 40) * boundScale); }
static uint32_t cMlp, cCnnF, cCnnR, cPend;
static void calibrate() {
  if (spinPerUs == 0) { spinPerUs = 1; const uint32_t c = measureC('S', 100000, 20000 + 100000 / 20, 40); spinPerUs = 100000.0f / c; }
  if (!cMlp) {
    cMlp = measureC('M', 1, 10000, 200); cPend = measureC('P', 0, 5000, 400); cCnnF = measureC('F', 0, 100000, 40); if (cnnToRam()) cCnnR = measureC('C', 0, 100000, 40);
    Serial.printf("C,spin_per_us,%.3f,mlp,%u,pend,%u,cnn_flash,%u,cnn_ram,%u\n", spinPerUs, (unsigned)cMlp, (unsigned)cPend, (unsigned)cCnnF, (unsigned)cCnnR);
  }
}

/* ================= flash traffic on core 0 ================= */
static bool isFull = false;
static const uint32_t KEEP = 296;                                        // sectors from here on are only used by the wear test and are kept for a later check
static bool fillBench() {                                                // every sector holds data, as after an old image
  for (uint32_t k = 0; k < KEEP; k++) {
    if (esp_partition_erase_range(bench, k * SEC, SEC) != ESP_OK || esp_partition_write(bench, k * SEC, wbuf, SEC) != ESP_OK) return false;
    vTaskDelay(1);
  }
  return isFull = true;
}
static void openLog() { LittleFS.remove("/log.bin"); logFile = LittleFS.open("/log.bin", "w"); if (!logFile) Serial.println("ERROR,log file did not open"); }
static uint32_t ldErr, ldBytes, updSec = 0;
static void traffic(const char *load, uint32_t durUs) {
  ldErr = ldBytes = 0; uint32_t n = 0, rec = 0; const int64_t tEnd = statFrom + durUs - 5000; int64_t nextLog = statFrom + 30000;
  const bool upd = strstr(load, "upd") != NULL, lg = strstr(load, "log") != NULL, nv = strstr(load, "nvs") != NULL, blk = strstr(load, "blk") != NULL;
  nRq = 0;
  while (esp_timer_get_time() < tEnd) {
    if (upd) {
      if (n % 8 == 0) rqNote(0);
      if (blk && updSec % 16 == 0 && esp_partition_erase_range(bench, (updSec % 256) * SEC, 16 * SEC) != ESP_OK) ldErr++;
      const uint32_t s = updSec % 256; bool ok = true;
      if (!blk) ok = esp_partition_erase_range(bench, s * SEC, SEC) == ESP_OK;
      if (ok) { if (esp_partition_write(bench, s * SEC, wbuf, SEC) == ESP_OK) ldBytes += SEC; else ldErr++; } else { ldErr++; }
      rqNote(1); updSec++; if (++n % 8 == 0) vTaskDelay(1);
    } else vTaskDelay(2);
    if ((lg || nv) && esp_timer_get_time() >= nextLog) {
      nextLog += 100000;
      if (lg) { if (logFile.write(wbuf, 256) != 256) ldErr++; logFile.flush(); ldBytes += 256; }
      if (nv) { if (prefs.putUInt("ctr", ++nvsCtr) != 4) ldErr++; }
      rec++;
    }
  }
}
#if defined XIPRAM                                                       // build with code and constants in external RAM: only the plain driver is used
static const char *modeName[] = {"xipram", "idle", "whole", "sliced", "fixed", "gap", "server", "tolerance"};
bool skip(FgMode m) { return m != FG_NATIVE; }
#elif defined HWSUS                                                             // build with the SDK's hardware suspend: only the plain driver is used
static const char *modeName[] = {"hwsuspend", "idle", "whole", "sliced", "fixed", "gap", "server", "tolerance"};
bool skip(FgMode m) { return m != FG_NATIVE; }
#else
static const char *modeName[] = {"native", "idle", "whole", "sliced", "fixed", "gap", "server", "tolerance"};
bool skip(FgMode m) { return false; }
#endif
static void runSet(const char *exp, FgMode m, const char *load, uint32_t durMs, bool dump) {
  if (strstr(load, "upd") && !isFull) fillBench();
  if (strstr(load, "log")) openLog();
  rec = !dump && m != FG_NATIVE && m != FG_IDLE && m != FG_FIXED && strncmp(exp, "sens", 4); missLeft = -1; fgLogFrozen = false; fgLogRing = rec;
  fgLogMax = dump || rec ? 1200 : 0; traceMax = dump || rec ? 4000 : 0;
  rtBegin(m); traffic(load, durMs * 1000); rtEnd(exp, modeName[m], load, durMs * 1000, ldErr, ldBytes);
  if (strstr(load, "log")) logFile.close();
  if (dump) dumpLogs();
  if (rec && missLeft >= 0) dumpFault();
  rec = false; fgLogRing = false;
  vTaskDelay(20);
}
static void add(char kind, uint32_t T, uint32_t arg, uint32_t c) { Rt &r = rt[nRt]; r = {}; r.kind = kind; r.T = r.D = T; r.arg = arg; r.C = c; bound[nRt] = withMargin(c); nRt++; }
static void appSet() { nRt = 0; add('P', 5000, 0, cPend); add('M', 20000, 1, cMlp); add('F', 100000, 0, cCnnF); }

static bool cnnToMap() {
  if (cnnMapOk) return true;
  const esp_partition_t *app = esp_ota_get_running_partition(); esp_partition_mmap_handle_t h; const void *base; if (esp_partition_mmap(app, 0, app->size, ESP_PARTITION_MMAP_DATA, &base, &h) != ESP_OK) { Serial.println("ERROR,mapping"); return false; }
  auto at = [&](const void *p) { const size_t a = spi_flash_cache2phys(p); return (const int8_t *)base + (a - app->address); };
  cnnMap = {at(CN_W_c1), at(CN_W_c2), at(CN_W_c3), at(CN_W_f1), at(CN_W_f2), cnnFlash.b1, cnnFlash.b2, cnnFlash.b3, cnnFlash.bf1, cnnFlash.bf2};
  const int d = memcmp(cnnMap.c1, CN_W_c1, sizeof CN_W_c1) | memcmp(cnnMap.f1, CN_W_f1, sizeof CN_W_f1) | memcmp(cnnMap.f2, CN_W_f2, sizeof CN_W_f2);
  Serial.printf("MAP,app,0x%x,weights,%p,phys,0x%x,mapped,%p,differ,%d\n", (unsigned)app->address, (const void *)CN_W_f1, (unsigned)spi_flash_cache2phys(CN_W_f1), (const void *)cnnMap.f1, d);
  return cnnMapOk = !d;
}
static void expMapApp(uint32_t sec, uint32_t reps) {                      // the application set with the model behind a mapping of the flash
  if (!cnnToMap()) return;
  const uint32_t c = measureC('G', 0, 100000, 40);
  Serial.printf("C3,cnn_mapped,%u\n", (unsigned)c);
  for (uint32_t q = 0; q < reps; q++) for (const char *l : {"none", "upd", "updblk"}) for (FgMode m : {FG_NATIVE, FG_SLICED}) { if (skip(m) || (l[0] == 'n' && m != FG_NATIVE)) continue; nRt = 0; add('P', 5000, 0, cPend); add('M', 20000, 1, cMlp); add('G', 100000, 0, c); runSet("xapp", m, l, sec * 1000, false); }
}
/* ================= single operations ================= */
static volatile bool wReady, wRun, wDone; static volatile uint32_t gN; static int64_t gA[64], gB[64];
static void IRAM_ATTR witnessTask(void *) {
  for (;;) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    uint32_t n = 0; int64_t p = esp_timer_get_time(); wReady = true;
    while (wRun) { const int64_t t = esp_timer_get_time(); if (t - p > 30 && n < 64) { gA[n] = p; gB[n] = t; n++; } p = t; }
    gN = n; wDone = true;
  }
}
static void witOn() { wReady = false; wDone = false; wRun = true; xTaskNotifyGive(hWit); while (!wReady) taskYIELD(); }
static void witOff() { delayMicroseconds(100); wRun = false; while (!wDone) taskYIELD(); }
static const char *opName[] = {"read", "write", "erase", "erase_blank", "block", "nvs", "lfs"};
static int notBlank(uint32_t off, uint32_t len) { int n = 0; for (uint32_t o = 0; o < len; o += SEC) { uint32_t m = len - o < SEC ? len - o : SEC; if (esp_partition_read(bench, off + o, rbuf, m) != ESP_OK) return -9; for (uint32_t k = 0; k < m; k++) n += rbuf[k] != 0xFF; } return n; }
static void single(Op op, uint32_t len, uint32_t reps) {
  for (uint32_t i = 0; i < reps; i++) {
    uint32_t off = 0; int before = -1;
    if (op == O_WRITE) { off = (i * (len < 256 ? 256 : len)) % bench->size; if (off % SEC == 0 || len == SEC) esp_partition_erase_range(bench, off, SEC); }
    if (op == O_ERASE || op == O_ERASEB || op == O_BLOCK) { off = (i * len) % bench->size; if (op == O_ERASEB) esp_partition_erase_range(bench, off, SEC); before = notBlank(off, len); }
    vTaskDelay(5);
    witOn(); delayMicroseconds(300 + (i * 137) % 1000);
    const int64_t a = esp_timer_get_time(); esp_err_t e = ESP_FAIL;
    switch (op) {
      case O_READ: e = esp_partition_read(bench, (i % 256) * SEC, rbuf, len); break;
      case O_WRITE: e = esp_partition_write(bench, off, wbuf, len); break;
      case O_ERASE: case O_ERASEB: case O_BLOCK: e = esp_partition_erase_range(bench, off, len); break;
      case O_NVS: e = prefs.putUInt("ctr", ++nvsCtr) == 4 ? ESP_OK : ESP_FAIL; break;
      case O_LFS: e = logFile.write(wbuf, len) == len ? ESP_OK : ESP_FAIL; logFile.flush(); break;
    }
    const int64_t b = esp_timer_get_time(); witOff();
    uint32_t mx = 0, tot = 0, mi = 0; for (uint32_t k = 0; k < gN; k++) { uint32_t g = gB[k] - gA[k]; tot += g; if (g > mx) { mx = g; mi = k; } }
    int bad = 0;
    if (op == O_WRITE) { esp_partition_read(bench, off, rbuf, len); for (uint32_t k = 0; k < len; k++) bad += rbuf[k] != wbuf[k]; }
    if (op == O_ERASE || op == O_ERASEB || op == O_BLOCK) { bad = notBlank(off, len); for (uint32_t o = 0; o < len && op != O_ERASEB; o += SEC) esp_partition_write(bench, off + o, wbuf, SEC); }
    Serial.printf("E,%s,%u,%u,%d,%d,%u,%u,%u,%d,%d,%d\n", opName[op], (unsigned)len, (unsigned)i, (int)(b - a), (int)(gN ? gA[mi] - a : -1), (unsigned)mx, (unsigned)tot, (unsigned)gN, (int)e, before, bad);
  }
}
static void expSingle(uint32_t reps) {
  Serial.println("HEAD,E,op,len,i,call_us,delay_us,max_stall_us,sum_stall_us,stalls,err,bytes_with_data_before,wrong_bytes_after");
  for (uint32_t n : {64, 256, 1024, 4096}) single(O_READ, n, reps);
  for (uint32_t n : {16, 64, 128, 256, 512, 1024, 2048, 4096}) single(O_WRITE, n, reps);
  fillBench();
  single(O_ERASE, SEC, 256 > reps ? reps : 256); single(O_ERASEB, SEC, reps / 2); fillBench(); single(O_BLOCK, 65536, 32);
  single(O_NVS, 4, reps * 2); openLog(); single(O_LFS, 256, reps); logFile.close();
  fillBench();
}
// How long after the call does the stall begin, when another operation has just ended?
static void expDelay(uint32_t reps) {
  Serial.println("HEAD,D,core1,gap_us,i,call_us,delay_us,stall_us");
  esp_partition_erase_range(bench, 0, 16 * SEC); uint32_t pos = 0;
  for (int busy = 1; busy >= 0; busy--) for (uint32_t g : {0, 100, 300, 600, 1000, 1500, 2000, 3000, 5000, 10000}) for (uint32_t i = 0; i < reps; i++) {
    if (pos + 512 > 16 * SEC) { esp_partition_erase_range(bench, 0, 16 * SEC); pos = 0; }
    vTaskDelay(12); if (busy) witOn(); delayMicroseconds(200 + (i * 173) % 1000);
    esp_partition_write(bench, pos, wbuf, 256); const int64_t z = esp_timer_get_time(); while (esp_timer_get_time() - z < g) {}
    const int64_t a = esp_timer_get_time(); esp_partition_write(bench, pos + 256, wbuf, 256); const int64_t b = esp_timer_get_time(); pos += 512;
    int d = -1, st = -1;
    if (busy) { witOff(); for (uint32_t k = 0; k < gN; k++) if (gB[k] > a && (int)(gB[k] - gA[k]) > st) { st = gB[k] - gA[k]; d = gA[k] - a; } }
    Serial.printf("D,%s,%u,%u,%d,%d,%d\n", busy ? "busy" : "idle", (unsigned)g, (unsigned)i, (int)(b - a), d, st);
  }
  isFull = false;
}
// The same question for a write that follows a long write, an erase or an erase slice.
static void expAfter(uint32_t reps, bool noSleep) {
  if (noSleep) { fgMode = FG_IDLE; fgTasks(NULL, 0); fgStart(esp_timer_get_time()); fgMode = FG_NATIVE; }
  Serial.println("HEAD,A,core1,before,gap_us,i,call_us,delay_us,stall_us");
  static const char *bn[] = {"write256", "write4k", "erase", "slices"};
  for (int busy = 1; busy >= 0; busy--) for (int p = 0; p < 4; p++) for (uint32_t g : {0, 500, 1000, 1500, 2000, 3000}) for (uint32_t i = 0; i < reps; i++) {
    const uint32_t s = 4 + i % 32, x = 2; if (i % 16 == 0) esp_partition_erase_range(bench, x * SEC, SEC);
    if (p == 1) esp_partition_erase_range(bench, s * SEC, SEC);
    vTaskDelay(12); if (busy) witOn(); delayMicroseconds(200 + (i * 173) % 1000);
    if (p == 0) esp_partition_write(bench, x * SEC + 2048 + (i % 8) * 256, wbuf, 256);
    else if (p == 1) esp_partition_write(bench, s * SEC, wbuf, SEC);
    else if (p == 2) esp_partition_erase_range(bench, s * SEC, SEC);
    else { FgErase r; fgEraseSector(esp_flash_default_chip, bench->address + s * SEC, 1000, 100, &r); }
    const int64_t z = esp_timer_get_time(); while (esp_timer_get_time() - z < g) {}
    const int64_t a = esp_timer_get_time(); esp_partition_write(bench, x * SEC + (i % 8) * 256, wbuf, 256); const int64_t b = esp_timer_get_time();
    int d = -1, st = -1;
    if (busy) { witOff(); for (uint32_t k = 0; k < gN; k++) if (gB[k] > a && (int)(gB[k] - gA[k]) > st) { st = gB[k] - gA[k]; d = gA[k] - a; } }
    if (p >= 2) esp_partition_write(bench, s * SEC, wbuf, SEC);
    Serial.printf("A,%s,%s,%u,%u,%d,%d,%d\n", busy ? "busy" : "idle", bn[p], (unsigned)g, (unsigned)i, (int)(b - a), d, st);
  }
  if (noSleep) fgStop();
  isFull = false;
}
// Erase in slices of a fixed length. Checks: sector blank, neighbours unchanged.
static uint32_t crcOf(uint32_t off, uint32_t len) { uint32_t c = 0; for (uint32_t o = 0; o < len; o += SEC) { esp_partition_read(bench, off + o, rbuf, SEC); c = esp_rom_crc32_le(c, rbuf, SEC); } return c; }
static void expSlices(uint32_t reps) {
  Serial.println("HEAD,L,slice_us,i,err,slices,active_us,max_stall_seen_us,max_run_us,max_suspend_us,odd,bytes_left,neighbours_ok");
  if (!isFull) fillBench();
  for (uint32_t L : {40000, 10000, 5000, 3000, 2000, 1500, 1000, 700, 500, 300}) for (uint32_t i = 0; i < reps; i++) {
    const uint32_t s = 1 + (i * 7) % 250; const uint32_t before = crcOf((s - 1) * SEC, SEC) ^ crcOf((s + 1) * SEC, SEC);
    vTaskDelay(5); FgErase r; witOn(); delayMicroseconds(200);
    esp_err_t e = fgEraseSector(esp_flash_default_chip, bench->address + s * SEC, L, 200, &r);
    witOff(); uint32_t mx = 0; for (uint32_t k = 0; k < gN; k++) if (gB[k] - gA[k] > mx) mx = gB[k] - gA[k];
    const int left = notBlank(s * SEC, SEC); const bool ok = (crcOf((s - 1) * SEC, SEC) ^ crcOf((s + 1) * SEC, SEC)) == before;
    Serial.printf("L,%u,%u,%d,%u,%u,%u,%u,%u,%u,%d,%d\n", (unsigned)L, (unsigned)i, (int)e, (unsigned)r.slices, (unsigned)r.activeUs, (unsigned)mx, (unsigned)r.maxHoldUs, (unsigned)r.maxSuspendUs, (unsigned)r.notSuspended, left, (int)ok);
    if (e != ESP_OK) { Serial.println("ERROR,sliced erase"); vTaskDelay(500); }
    esp_partition_erase_range(bench, s * SEC, SEC); esp_partition_write(bench, s * SEC, wbuf, SEC);
  }
}
// The same for 64 KB block erases. Slice length 0: the plain driver.
static void expBlockSlices(uint32_t reps) {
  Serial.println("HEAD,U,slice_us,i,err,slices,active_us,call_us,max_hold_us,max_suspend_us,bytes_left,neighbours_ok");
  if (!isFull) fillBench();
  const uint32_t BL = 65536;
  for (uint32_t L : {0, 20000, 5000, 2000, 1000, 500, 300}) for (uint32_t i = 0; i < reps; i++) {
    const uint32_t b = 1 + (i * 3) % 14, o = b * BL; const uint32_t before = crcOf(o - SEC, SEC) ^ crcOf(o + BL, SEC);
    vTaskDelay(5); FgErase r = {}; const int64_t a = esp_timer_get_time(); const esp_err_t e = L ? fgEraseUnit(esp_flash_default_chip, bench->address + o, BL, L, 200, &r) : esp_partition_erase_range(bench, o, BL); const int64_t z = esp_timer_get_time();
    const int left = notBlank(o, BL); const bool ok = (crcOf(o - SEC, SEC) ^ crcOf(o + BL, SEC)) == before;
    Serial.printf("U,%u,%u,%d,%u,%u,%u,%u,%u,%d,%d\n", (unsigned)L, (unsigned)i, (int)e, (unsigned)r.slices, (unsigned)r.activeUs, (unsigned)(z - a), (unsigned)r.maxHoldUs, (unsigned)r.maxSuspendUs, left, (int)ok);
    if (left) esp_partition_erase_range(bench, o, BL);
    for (uint32_t k = 0; k < 16; k++) esp_partition_write(bench, o + k * SEC, wbuf, SEC);
  }
}
// A core that reads the flash through the cache while the other core erases a sector: longest wait for one read.
static const uint32_t *mapped = NULL; static const uint32_t MAPLEN = 512 * 1024;
static uint32_t *refw = NULL; static volatile uint32_t mBad;              // what the reads must return
static volatile uint32_t mMax, mReads, mOver; static volatile int mMode = 0; static int64_t mT;
static void IRAM_ATTR readTask(void *) {
  for (;;) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    uint32_t n = 0, mx = 0, ov = 0, pos = 0, bd = 0; volatile uint32_t x; const int64_t a = esp_timer_get_time(); uint32_t p = esp_cpu_get_cycle_count(); wReady = true;
    while (wRun) { x = mapped[pos]; if (refw && x != refw[pos / 16]) bd++; pos += 16; if (pos >= MAPLEN / 4) pos = 0; const uint32_t q = esp_cpu_get_cycle_count(); const uint32_t g = q - p; p = q; if (g > mx) mx = g; if (g > 2400) ov++; n++; }
    (void)x; mT = esp_timer_get_time() - a; mMax = mx; mReads = n; mOver = ov; mBad = bd; wDone = true;
  }
}
static void expMiss(uint32_t reps) {
  static TaskHandle_t h = NULL; if (!h) { esp_partition_mmap_handle_t mh; const void *p; if (esp_partition_mmap(esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, NULL), 0, MAPLEN, ESP_PARTITION_MMAP_DATA, &p, &mh) != ESP_OK) { Serial.println("ERROR,mmap"); return; } mapped = (const uint32_t *)p; xTaskCreatePinnedToCore(readTask, "read", 4096, NULL, 10, &h, 1); }
  if (!refw && (refw = (uint32_t *)heap_caps_malloc(MAPLEN / 16, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT))) { const esp_partition_t *ap = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, NULL); for (uint32_t o = 0; o < MAPLEN; o += SEC) { esp_partition_read(ap, o, rbuf, SEC); for (uint32_t k = 0; k < SEC; k += 64) memcpy(&refw[(o + k) / 64], rbuf + k, 4); } }
  Serial.println("HEAD,M,op,i,err,call_us,longest_read_ns,reads,reads_over_10us,time_us,wrong_bytes,wrong_reads");
  if (!isFull) fillBench();
  for (const char *op : {"none", "write", "erase", "sliced"}) for (uint32_t i = 0; i < reps; i++) {
    if (!strcmp(op, "sliced") && skip(FG_SLICED)) break;
    const uint32_t s = 1 + (i * 7) % 240; if (op[0] == 'w') esp_partition_erase_range(bench, s * SEC, SEC);
    vTaskDelay(5); wReady = wDone = false; wRun = true; xTaskNotifyGive(h); while (!wReady) taskYIELD(); delayMicroseconds(100);
    esp_err_t e = ESP_OK; const int64_t a = esp_timer_get_time();
    if (op[0] == 'n') delayMicroseconds(5000); else if (op[0] == 'w') e = esp_partition_write(bench, s * SEC, wbuf, SEC); else if (op[0] == 'e') e = esp_partition_erase_range(bench, s * SEC, SEC);
    else { FgErase r; e = fgEraseSector(esp_flash_default_chip, bench->address + s * SEC, 300, 200, &r); }
    const int64_t b = esp_timer_get_time(); wRun = false; while (!wDone) taskYIELD();
    int bad = 0; if (op[0] == 'e' || op[0] == 's') { bad = notBlank(s * SEC, SEC); esp_partition_write(bench, s * SEC, wbuf, SEC); }
    if (op[0] != 'n') { esp_partition_read(bench, s * SEC, rbuf, SEC); for (uint32_t k = 0; k < SEC; k++) bad += rbuf[k] != wbuf[k]; }
    Serial.printf("M,%s,%u,%d,%u,%u,%u,%u,%u,%d,%u\n", op, (unsigned)i, (int)e, (unsigned)(b - a), (unsigned)(mMax * 1000ull / 240), (unsigned)mReads, (unsigned)mOver, (unsigned)mT, bad, (unsigned)mBad);
  }
}
static void expWear(uint32_t cycles) {
  Serial.println("HEAD,W,sector,cycle,erase_us,write_us,temp_c");
  for (uint32_t c = 1; c <= cycles; c++) for (uint32_t s = 252; s < 256; s++) {
    const int64_t a = esp_timer_get_time(); esp_err_t e = esp_partition_erase_range(bench, s * SEC, SEC); const int64_t b = esp_timer_get_time();
    if (e == ESP_OK) e = esp_partition_write(bench, s * SEC, wbuf, SEC);
    if (e != ESP_OK) { Serial.println("ERROR,wear"); return; }
    if (c % 10 == 0 || c <= 10) Serial.printf("W,%u,%u,%u,%u,%.1f\n", (unsigned)s, (unsigned)c, (unsigned)(b - a), (unsigned)(esp_timer_get_time() - b), temperatureRead());
    vTaskDelay(1);
  }
}
// How short may a slice be? At most cap slices, then the rest of the erase in one piece.
static void expShort(uint32_t reps, uint32_t cap) {
  Serial.println("HEAD,N,slice_us,i,err,slices,ended,active_us,rest_us,max_hold_us,max_suspend_us,bytes_left");
  if (!isFull) fillBench();
  for (uint32_t L : {1000, 700, 500, 400, 300, 250, 200, 170, 150, 130, 110, 90, 70, 50, 30}) for (uint32_t i = 0; i < reps; i++) {
    const uint32_t s = 1 + (i * 7) % 250; FgErase r; bool ended; uint32_t rest; vTaskDelay(3);
    const esp_err_t e = fgEraseCapped(esp_flash_default_chip, bench->address + s * SEC, L, 100, cap, &r, &ended, &rest);
    const int left = notBlank(s * SEC, SEC);
    Serial.printf("N,%u,%u,%d,%u,%d,%u,%u,%u,%u,%d\n", (unsigned)L, (unsigned)i, (int)e, (unsigned)r.slices, (int)ended, (unsigned)r.activeUs, (unsigned)rest, (unsigned)r.maxHoldUs, (unsigned)r.maxSuspendUs, left);
    if (e != ESP_OK) { Serial.println("ERROR,short"); vTaskDelay(500); }
    esp_partition_erase_range(bench, s * SEC, SEC); esp_partition_write(bench, s * SEC, wbuf, SEC);
  }
}
// Does the erase time depend on what the sector holds?
static void expPattern(uint32_t reps) {
  Serial.println("HEAD,B,pattern,i,erase_us,bytes_left");
  static const char *nm[] = {"blank", "one_byte", "one_page", "zeros", "random"}; uint8_t *z = (uint8_t *)heap_caps_calloc(1, SEC, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT); if (!z) return;
  for (int p = 0; p < 5; p++) for (uint32_t i = 0; i < reps; i++) {
    const uint32_t s = 1 + (i * 7) % 250; esp_partition_erase_range(bench, s * SEC, SEC); esp_partition_erase_range(bench, s * SEC, SEC);
    if (p == 1) esp_partition_write(bench, s * SEC + 100, z, 4); else if (p == 2) esp_partition_write(bench, s * SEC, wbuf, 256); else if (p == 3) esp_partition_write(bench, s * SEC, z, SEC); else if (p == 4) esp_partition_write(bench, s * SEC, wbuf, SEC);
    vTaskDelay(3); const int64_t a = esp_timer_get_time(); esp_partition_erase_range(bench, s * SEC, SEC); const int64_t b = esp_timer_get_time();
    Serial.printf("B,%s,%u,%u,%d\n", nm[p], (unsigned)i, (unsigned)(b - a), notBlank(s * SEC, SEC));
  }
  free(z); isFull = false;
}
// After a stall, how early does the system tick release a job? One periodic task, erases without a gate at random moments.
static void expEarly(uint32_t reps) {
  Serial.println("HEAD,Y,i,stall_us,earliest_us,latest_us,end_phase_us");
  if (!isFull) fillBench();
  nRt = 1; rt[0] = {}; rt[0].kind = 'S'; rt[0].T = rt[0].D = 1000; rt[0].arg = 10; bound[0] = 100; fgLogMax = 0; traceMax = 4000;
  rtBegin(FG_NATIVE);
  for (uint32_t i = 0; i < reps; i++) {
    const uint32_t s = 1 + (i * 7) % 250; vTaskDelay(4 + i % 3); delayMicroseconds((i * 377) % 1000); traceN = 0; delayMicroseconds(5);
    const int64_t a = esp_timer_get_time(); esp_partition_erase_range(bench, s * SEC, SEC); const int64_t b = esp_timer_get_time();
    vTaskDelay(5); int32_t lo = INT32_MAX, hi = INT32_MIN; const uint32_t n1 = traceN;
    for (uint32_t k = 0; k + 3 < n1; k += 4) { const int64_t st = (int64_t)(int32_t)trace[k + 2] + statFrom; if (st < b - 200) continue; const int32_t d = (int32_t)(st - (gT0 + (int64_t)trace[k + 1] * 1000)); if (d < lo) lo = d; if (d > hi) hi = d; }
    Serial.printf("Y,%u,%u,%d,%d,%u\n", (unsigned)i, (unsigned)(b - a), (int)lo, (int)hi, (unsigned)((b - gT0) % 1000));
    esp_partition_write(bench, s * SEC, wbuf, SEC);
  }
  fgStop(); stopAll = true; statOn = false; while (running_ > 0) ulTaskNotifyTake(pdTRUE, 50);
}
// A job is released during a stall: how long after the end of the stall does it start, with and without the interrupt to core 1?
static void expLate(uint32_t reps) {
  Serial.println("HEAD,X,kick,i,stall_us,released_before_end_us,start_after_end_us");
  nRt = 1; rt[0] = {}; rt[0].kind = 'S'; rt[0].T = rt[0].D = 4000; rt[0].arg = 10; bound[0] = 100; fgLogMax = 0; traceMax = 4000;
  for (int v = 0; v < 2; v++) {
    rtBegin(FG_NATIVE);
    for (uint32_t i = 0; i < reps; i++) {
      const uint32_t L = 600 + (i * 613) % 1900, before = 100 + (i * 377) % (L - 200);
      int64_t now = esp_timer_get_time(); uint32_t k = (uint32_t)((now - gT0) / 4000) + 1; if (gT0 + (int64_t)k * 4000 - now < 3200) k++;
      const int64_t rel = gT0 + (int64_t)k * 4000; vTaskDelay(1); while (esp_timer_get_time() < rel - before) { } traceN = 0;
      const int64_t b = fgStall(L, v); vTaskDelay(3); int32_t s = INT32_MIN;
      for (uint32_t q = 0; q + 3 < traceN; q += 4) if (trace[q + 1] == k) s = (int32_t)((int64_t)(int32_t)trace[q + 2] + statFrom - b);
      Serial.printf("X,%d,%u,%u,%d,%d\n", v, (unsigned)i, (unsigned)L, (int)(b - rel), (int)s);
    }
    fgStop(); stopAll = true; statOn = false; while (running_ > 0) ulTaskNotifyTake(pdTRUE, 50);
  }
}
static void expCost() {
  Serial.println("HEAD,Q,tasks,slack_cycles,job_done_cycles,gate_cycles");
  for (int n = 1; n <= FG_MAX_TASKS; n++) { FgTask t[FG_MAX_TASKS]; for (int i = 0; i < n; i++) t[i] = {1000000u + i * 1000u, 1000000u + i * 1000u, 100, 0}; fgTasks(t, n); uint32_t a, b, c; fgCost(&a, &b, &c); Serial.printf("Q,%d,%u,%u,%u\n", n, (unsigned)a, (unsigned)b, (unsigned)c); vTaskDelay(2); }
}
static void expKeep() {                                                  // are the sectors of the wear test still correct?
  Serial.println("HEAD,G,sector,sliced,wrong_bytes");
  for (uint32_t s = KEEP; s < KEEP + 8; s++) { int bad = 0; esp_partition_read(bench, s * SEC, rbuf, SEC); for (uint32_t k = 0; k < SEC; k++) bad += rbuf[k] != wbuf[k]; Serial.printf("G,%u,%d,%d\n", (unsigned)s, (int)(s & 1), bad); }
}
// Wear of the sliced erase: four sectors erased in one piece, four in slices of 300 us.
static void expWear2(uint32_t cycles) {
  Serial.println("HEAD,V,sector,sliced,cycle,erase_active_us,slices,write_us,bytes_left,temp_c");
  for (uint32_t c = 1; c <= cycles; c++) for (uint32_t s = KEEP; s < KEEP + 8; s++) {
    const bool cut = s & 1; FgErase r = {}; esp_err_t e = fgEraseSector(esp_flash_default_chip, bench->address + s * SEC, cut ? 300 : 200000, cut ? 100 : 0, &r);
    const bool show = c % 10 == 0 || c <= 10; const int left = show ? notBlank(s * SEC, SEC) : 0;
    const int64_t b = esp_timer_get_time(); if (e == ESP_OK) e = esp_partition_write(bench, s * SEC, wbuf, SEC); const int64_t d = esp_timer_get_time();
    if (e != ESP_OK) { Serial.printf("ERROR,wear2,%d\n", (int)e); return; }
    if (show) Serial.printf("V,%u,%d,%u,%u,%u,%u,%d,%.1f\n", (unsigned)s, (int)cut, (unsigned)c, (unsigned)r.activeUs, (unsigned)r.slices, (unsigned)(d - b), left, temperatureRead());
    vTaskDelay(1);
  }
}
// Restarts the chip while an erase is suspended. The state is kept in RTC memory, so the test goes on after each restart.
struct Crash { uint32_t magic, k, n, sector, slices, crcN, sr2, finished, size; };
static RTC_NOINIT_ATTR Crash cr; static uint8_t bootSr1, bootSr2; static bool bootResumed;
static const uint32_t CRASH = 0x5AFE0C1Au;
static uint8_t sr2Now() { uint8_t v = 0; fgCommand(esp_flash_default_chip, 0x35, 0, 0, 0, &v, 1); return v; }
static uint8_t sr1Now() { uint8_t v = 0; fgCommand(esp_flash_default_chip, 0x05, 0, 0, 0, &v, 1); return v; }
static void crashNext() {
  if (cr.size == 65536) { cr.sector = 16 * (1 + (cr.k * 3) % 14); cr.slices = 1 + (cr.k * 37) % 180; } else { cr.sector = 1 + (cr.k * 7) % 250; cr.slices = 1 + (cr.k * 13) % 40; }
  cr.crcN = crcOf((cr.sector - 1) * SEC, SEC) ^ crcOf(cr.sector * SEC + cr.size, SEC);
  bool fin; fgEraseLeave(esp_flash_default_chip, bench->address + cr.sector * SEC, 300, cr.slices, &fin, cr.size); cr.finished = fin; cr.sr2 = sr2Now();
  Serial.flush(); vTaskDelay(20); cr.magic = CRASH;
  if (cr.k & 1) esp_rom_software_reset_system(); else esp_restart();
}
static void expCrash(uint32_t n, uint32_t size) {
  Serial.println("HEAD,K,k,reset,slices,finished_before,sr2_before,sr1_at_boot,sr2_at_boot,resumed,bytes_left,neighbours_ok,erase_err,left_after_erase,write_err,wrong_after_write");
  fillBench(); cr.k = 0; cr.n = n; cr.size = size; crashNext();
}
static void crashCheck() {                                               // called after the restart
  const uint32_t s = cr.sector, Z = cr.size; const int left = notBlank(s * SEC, Z); const bool ok = (crcOf((s - 1) * SEC, SEC) ^ crcOf(s * SEC + Z, SEC)) == cr.crcN;
  const esp_err_t e = esp_partition_erase_range(bench, s * SEC, Z); const int after = notBlank(s * SEC, Z);
  esp_err_t w = ESP_OK; int bad = 0; for (uint32_t q = s; q < s + Z / SEC; q++) { w |= esp_partition_write(bench, q * SEC, wbuf, SEC); esp_partition_read(bench, q * SEC, rbuf, SEC); for (uint32_t k = 0; k < SEC; k++) bad += rbuf[k] != wbuf[k]; }
  Serial.printf("\nK,%u,%s,%u,%u,%u,%u,%u,%d,%d,%d,%d,%d,%d,%d\n", (unsigned)cr.k, cr.k & 1 ? "system" : "restart", (unsigned)cr.slices, (unsigned)cr.finished, (unsigned)cr.sr2, (unsigned)bootSr1, (unsigned)bootSr2, (int)bootResumed, left, (int)ok, (int)e, after, (int)w, bad);
  cr.magic = 0;
  if (++cr.k < cr.n) crashNext();
  Serial.println("END");
}
/* ================= random task sets ================= */
static uint32_t rng; static uint32_t rnd() { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng; } static float rndf() { return (rnd() >> 8) / 16777216.0f; }
static bool shortT = false;                                              // random sets with a short period: 1, 2 or 3 ms
static bool shortD = false;                                              // random sets with deadlines shorter than the periods
static bool schedulable() {                                              // response time test without flash work, jobs may be released a little early
  for (int i = 0; i < nRt; i++) { uint32_t R = bound[i], p = 0; while (R != p && R <= rt[i].D) { p = R; R = bound[i]; for (int j = 0; j < i; j++) if (rt[j].c0 == rt[i].c0) R += (p + fgLim.early + rt[j].T - 1) / rt[j].T * bound[j]; } if (R > rt[i].D) return false; }
  return true;
}
static void makeSet(uint32_t seed) {
  rng = seed * 2654435761u + 1; for (int i = 0; i < 8; i++) rnd();
  static const uint32_t per[] = {2, 4, 5, 8, 10, 16, 20, 25, 40, 50, 80, 100}, perS[] = {4, 5, 6, 7, 9, 11, 13, 17, 19, 23, 29, 31};
  for (;;) {
    const int n = 2 + rnd() % 4; const float U = 0.1f + 0.65f * rndf(); uint32_t p[5]; int m = 0;
    if (shortT) p[m++] = 1 + seed % 3;
    while (m < n) { uint32_t x = shortT ? perS[rnd() % 12] : per[rnd() % 12]; bool dup = false; for (int k = 0; k < m; k++) dup |= p[k] == x; if (!dup) p[m++] = x; }
    for (int a = 1; a < n; a++) for (int b = a; b > 0 && p[b] < p[b - 1]; b--) std::swap(p[b], p[b - 1]);
    float left = U; nRt = 0;
    for (int k = 0; k < n; k++) { float nx = k == n - 1 ? 0 : left * powf(rndf(), 1.0f / (n - 1 - k)); uint32_t c = (left - nx) * p[k] * 1000; left = nx; if (c < 100) c = 100; add('S', p[k] * 1000, (uint32_t)(c * spinPerUs), c); }
    if (shortD) {                                                        // deadlines of 30 to 100 % of the period, priorities by deadline
      for (int k = 0; k < n; k++) { uint32_t d = rt[k].T * (0.3f + 0.7f * rndf()); rt[k].D = d / 100 * 100; }
      for (int a = 1; a < n; a++) for (int b = a; b > 0 && rt[b].D < rt[b - 1].D; b--) { std::swap(rt[b], rt[b - 1]); std::swap(bound[b], bound[b - 1]); }
    }
    if (schedulable()) return;
  }
}
static void expRandom(uint32_t from, uint32_t count, uint32_t ms, uint32_t only) {          // only: 0 all modes, else mode number + 1
  if (!isFull) fillBench();
  for (uint32_t s = from; s < from + count; s++) for (FgMode m : {FG_NATIVE, FG_IDLE, FG_WHOLE, FG_FIXED, FG_GAP, FG_SLICED, FG_SERVER, FG_TOL}) { if (skip(m) || (only && m != (FgMode)(only - 1))) continue; makeSet(s); char e[16]; snprintf(e, sizeof e, "rand%u", (unsigned)s); runSet(e, m, "upd", ms, false); }
}
static void expRandomD(uint32_t from, uint32_t count, uint32_t ms, uint32_t only) {
  if (!isFull) fillBench();
  shortD = true;
  for (uint32_t s = from; s < from + count; s++) for (FgMode m : {FG_NATIVE, FG_GAP, FG_SLICED, FG_SERVER, FG_TOL}) { if (skip(m) || (only && m != (FgMode)(only - 1))) continue; makeSet(s); char e[16]; snprintf(e, sizeof e, "rdl%u", (unsigned)s); runSet(e, m, "upd", ms, false); }
  shortD = false;
}
static void expRandomT(uint32_t from, uint32_t count, uint32_t ms) {       // short periods without common multiples: the time between two jobs is seldom long
  if (!isFull) fillBench();
  shortT = true;
  for (uint32_t s = from; s < from + count; s++) for (FgMode m : {FG_NATIVE, FG_GAP, FG_SLICED, FG_SERVER}) { if (skip(m)) continue; makeSet(s); char e[16]; snprintf(e, sizeof e, "rst%u", (unsigned)s); runSet(e, m, "upd", ms, false); }
  shortT = false;
}
static void expSpor(uint32_t from, uint32_t count, uint32_t ms, uint32_t only); static void appSetS(); static void sporLine();
static void expTol(uint32_t ms, uint32_t sec) {                          // the rule TOL with all task sets: random sets, application set, tasks that react to events
  expRandom(1, 200, ms, FG_TOL + 1); expRandomD(1, 50, ms, FG_TOL + 1);
  shortT = true; for (uint32_t s = 1; s <= 60; s++) { makeSet(s); char e[16]; snprintf(e, sizeof e, "rst%u", (unsigned)s); runSet(e, FG_TOL, "upd", ms, false); } shortT = false;
  expSpor(1, 100, ms, FG_TOL + 1);
  for (int q = 0; q < 3; q++) for (const char *l : {"upd", "updblk", "upd+log+nvs"}) { appSet(); runSet("app", FG_TOL, l, sec * 1000, false); appSetS(); sporLine(); runSet("spoapp", FG_TOL, l, sec * 1000, false); }
}
/* the main comparison: all methods directly one after the other, so that the age of the flash is the same for all */
static void expMainR(uint32_t from, uint32_t count, uint32_t ms) {
  if (!isFull) fillBench();
  for (uint32_t s = from; s < from + count; s++) for (FgMode m : {FG_NATIVE, FG_IDLE, FG_FIXED, FG_GAP, FG_SERVER, FG_TOL, FG_SLICED}) { if (skip(m)) continue; rqUse(m == FG_SLICED); makeSet(s); char e[16]; snprintf(e, sizeof e, "rand%u", (unsigned)s); runSet(e, m, "upd", ms, false); }
  rqUse(false);
}
static void expMainD(uint32_t ms) {                                      // shorter deadlines, then short periods
  if (!isFull) fillBench();
  for (int q = 0; q < 2; q++) { (q ? shortT : shortD) = true;
    for (uint32_t s = 1; s <= (q ? 60 : 50); s++) for (FgMode m : {FG_NATIVE, FG_GAP, FG_SERVER, FG_TOL, FG_SLICED}) { if (skip(m)) continue; rqUse(m == FG_SLICED); makeSet(s); char e[16]; snprintf(e, sizeof e, q ? "rst%u" : "rdl%u", (unsigned)s); runSet(e, m, "upd", ms, false); }
    (q ? shortT : shortD) = false; }
  rqUse(false);
}
static void expMainApp(uint32_t sec, uint32_t reps) {
  for (uint32_t q = 0; q < reps; q++) {
    appSet(); runSet("app", FG_NATIVE, "none", sec * 1000, false);
    for (const char *l : {"nvs", "log", "upd", "updblk", "upd+log+nvs"}) for (FgMode m : {FG_NATIVE, FG_IDLE, FG_WHOLE, FG_FIXED, FG_GAP, FG_SERVER, FG_TOL, FG_SLICED}) { if (skip(m) || (m == FG_WHOLE && strcmp(l, "upd"))) continue; appSet(); runSet("app", m, l, sec * 1000, false); }
    const uint32_t keep = fgLim.sectorOnly; fgLim.sectorOnly = 1; if (!skip(FG_SLICED)) { appSet(); runSet("blksec", FG_SLICED, "updblk", sec * 1000, false); } fgLim.sectorOnly = keep;
  }
}
static void expMin(uint32_t ms) {                                        // longer shortest slices
  if (!isFull) fillBench();
  rqUse(true); char e[20]; const uint32_t keep = fgLim.sliceMin;
  for (uint32_t s = 1; s <= 40; s++) for (uint32_t v : {300, 1000, 2000, 4000}) { fgLim.sliceMin = v; makeSet(s); snprintf(e, sizeof e, "smin%u_%u", (unsigned)v, (unsigned)s); runSet(e, FG_SLICED, "upd", ms, false); }
  fgLim.sliceMin = keep; rqUse(false);
}
static void expProg(uint32_t ms) {                                       // all random sets once more with the slack test only: does the update always go on?
  if (!isFull) fillBench();
  rqUse(true); char e[20]; const uint32_t keep = fgLim.sliceMin;
  for (uint32_t s = 1; s <= 200; s++) { makeSet(s); snprintf(e, sizeof e, "rand%u", (unsigned)s); runSet(e, FG_SLICED, "upd", ms, false); }
  shortD = true; for (uint32_t s = 1; s <= 50; s++) { makeSet(s); snprintf(e, sizeof e, "rdl%u", (unsigned)s); runSet(e, FG_SLICED, "upd", ms, false); } shortD = false;
  shortT = true; for (uint32_t s = 1; s <= 60; s++) { makeSet(s); snprintf(e, sizeof e, "rst%u", (unsigned)s); runSet(e, FG_SLICED, "upd", ms, false); } shortT = false;
  for (uint32_t v : {1000, 2000, 4000}) { fgLim.sliceMin = v; for (uint32_t s = 1; s <= 40; s++) { makeSet(s); snprintf(e, sizeof e, "smin%u_%u", (unsigned)v, (unsigned)s); runSet(e, FG_SLICED, "upd", ms, false); } }
  fgLim.sliceMin = keep; rqUse(false);
}
// The deadline of the control task as a knob: how late may a job be, and what does that cost?
static void expDl(uint32_t sec) {
  for (uint32_t d : {5000, 4000, 3000, 2500, 2000, 1500, 1000, 800}) { appSet(); rt[0].D = d; char e[16]; snprintf(e, sizeof e, "dl%u", (unsigned)d); runSet(e, FG_SLICED, "upd", sec * 1000, false); }
  appSet(); runSet("dlgap", FG_GAP, "upd", sec * 1000, false); appSet(); runSet("dlnone", FG_NATIVE, "none", sec * 1000, false);
}
static void expApp(uint32_t sec, bool dump) {
  for (const char *l : {"none", "nvs", "log", "upd", "updblk", "upd+log+nvs"}) for (FgMode m : {FG_NATIVE, FG_IDLE, FG_SLICED}) { if (skip(m)) continue; if (!strcmp(l, "none") && m != FG_NATIVE) continue; appSet(); runSet("app", m, l, sec * 1000, false); }
  for (FgMode m : {FG_WHOLE, FG_FIXED, FG_GAP}) { if (skip(m)) continue; appSet(); runSet("app", m, "upd", sec * 1000, false); }
  for (FgMode m : {FG_FIXED, FG_GAP}) { if (skip(m)) continue; appSet(); runSet("app", m, "upd+log+nvs", sec * 1000, false); }
  if (dump) for (FgMode m : {FG_NATIVE, FG_IDLE, FG_SLICED}) { if (skip(m)) continue; appSet(); runSet("appdump", m, "upd", 2000, true); }
}
static void expSrv(uint32_t sec) {                                        // the offline method with the application set, the pendulums and one classifier
  for (const char *l : {"upd", "updblk", "upd+log+nvs"}) { appSet(); runSet("app", FG_SERVER, l, sec * 1000, false); }
  for (uint32_t T : {5000, 10000, 20000, 40000}) { nRt = 0; add('M', T, 1, cMlp); runSet("mlp", FG_SERVER, "upd", sec * 1000, false); }
}
static void expBlk(uint32_t sec) {                                        // 64 KB erases: the methods, and sliced erases block by block or sector by sector
  for (FgMode m : {FG_NATIVE, FG_IDLE, FG_FIXED, FG_GAP, FG_SERVER, FG_SLICED}) { if (skip(m)) continue; appSet(); runSet("blk", m, "updblk", sec * 1000, false); }
  const uint32_t keep = fgLim.sectorOnly; fgLim.sectorOnly = 1; for (FgMode m : {FG_GAP, FG_SERVER, FG_SLICED}) { if (skip(m)) continue; appSet(); runSet("blksec", m, "updblk", sec * 1000, false); } fgLim.sectorOnly = keep;
}
static void expSingleTask(uint32_t sec) {                                 // one classifier per period, the setting of the first study
  for (uint32_t T : {5000, 10000, 20000, 40000}) for (FgMode m : {FG_NATIVE, FG_IDLE, FG_WHOLE, FG_GAP, FG_SLICED}) { if (skip(m)) continue; nRt = 0; add('M', T, 1, cMlp); runSet("mlp", m, "upd", sec * 1000, false); }
  for (uint32_t T : {25000, 50000, 100000}) for (char k : {'F', 'C'}) for (FgMode m : {FG_NATIVE, FG_IDLE, FG_SLICED}) { if (skip(m)) continue; if (k == 'C' && !cnnRamOk) continue; nRt = 0; add(k, T, 0, k == 'F' ? cCnnF : cCnnR); runSet("cnn", m, "upd", sec * 1000, false); }
}
// Control of pendulums of different length: the shorter, the faster it falls.
static void expCtrl(uint32_t sec) {
  for (float cm : {60.0f, 30.0f, 15.0f, 8.0f, 4.0f}) {
    pendLength(cm); char e[16]; snprintf(e, sizeof e, "ctrl%d", (int)cm);
    appSet(); runSet(e, FG_NATIVE, "none", sec * 1000, false);
    for (const char *l : {"upd", "updblk"}) for (FgMode m : {FG_NATIVE, FG_IDLE, FG_GAP, FG_SLICED}) { if (skip(m)) continue; appSet(); runSet(e, m, l, sec * 1000, false); }
  }
  pendLength(15.0f);
}
// What if the execution times given to the gate are wrong?
static void expSens(uint32_t from, uint32_t count, uint32_t ms) {
  if (!isFull) fillBench();
  for (uint32_t s = from; s < from + count; s++) { makeSet(s); Rt keep[FG_MAX_TASKS]; memcpy(keep, rt, sizeof rt); const int n = nRt;
    for (float f : {0.25f, 0.5f, 0.75f, 0.9f, 1.0f, 1.25f, 1.5f, 2.0f}) { memcpy(rt, keep, sizeof rt); nRt = n; boundScale = f; for (int i = 0; i < n; i++) bound[i] = withMargin(rt[i].C); boundScale = 1; char e[20]; snprintf(e, sizeof e, "sens%d_%u", (int)(f * 100), (unsigned)s); runSet(e, FG_SLICED, "upd", ms, false); } }
}
// A sampling interrupt on core 1 that is not marked as safe for flash operations.
static gptimer_handle_t gt = NULL; static volatile int32_t isrMin; static volatile uint32_t isrSeen;
static bool onAlarm(gptimer_handle_t, const gptimer_alarm_event_data_t *, void *) {
  const int64_t now = esp_timer_get_time(); const int64_t d = now - isrBase; const int32_t k = d < 0 ? 0 : (int32_t)(d / isrT); const int32_t late = (int32_t)(d - (int64_t)k * isrT);
  if (isrSeen < 400) { isrSeen = isrSeen + 1; if (late < isrMin) isrMin = late; }
  if (isrStat) {
    if (isrLast >= 0 && k > isrLast + 1) isrLost = isrLost + (k - isrLast - 1);
    const uint32_t l = isrLast >= 0 && k > isrLast + 1 ? (uint32_t)((k - isrLast - 1) * isrT + late) : (uint32_t)late;   // delay of the oldest sample that was due
    isrServed = isrServed + 1; isrSum = isrSum + l; if (l > isrMax) isrMax = l; if (l > 70) isrLate = isrLate + 1; isrLast = k;
  }
  fgJobsDoneISR(0, k + 1);
  return false;
}
static void isrStart(void *) {                                           // runs on core 1, so the interrupt is served there
  gptimer_config_t c = {}; c.clk_src = GPTIMER_CLK_SRC_DEFAULT; c.direction = GPTIMER_COUNT_UP; c.resolution_hz = 1000000;
  gptimer_event_callbacks_t cb = {}; cb.on_alarm = onAlarm; gptimer_alarm_config_t a = {}; a.alarm_count = isrT; a.reload_count = 0; a.flags.auto_reload_on_alarm = true;
  if (gptimer_new_timer(&c, &gt) != ESP_OK || gptimer_register_event_callbacks(gt, &cb, NULL) != ESP_OK || gptimer_enable(gt) != ESP_OK || gptimer_set_alarm_action(gt, &a) != ESP_OK) { Serial.println("ERROR,timer"); gt = NULL; }
  else { isrMin = INT32_MAX; isrSeen = 0; isrBase = esp_timer_get_time() + isrT - 50; gptimer_start(gt); }
  xTaskNotifyGive(hMain); vTaskDelete(NULL);
}
static void expIsr(uint32_t sec) {
  Serial.println("HEAD,I,cond,mode,load,T_us,served,lost,max_late_us,mean_late_x100_us,later_than_50us,load_bytes,refused");
  if (!isFull) fillBench();
  for (uint32_t T : {2000, 1000, 500}) for (const char *l : {"none", "upd"}) for (FgMode m : {FG_NATIVE, FG_IDLE, FG_FIXED, FG_GAP, FG_SLICED}) {
    if (skip(m) || (l[0] == 'n' && m != FG_NATIVE)) continue;
    isrStat = false; isrT = T; isrC = 15; xTaskCreatePinnedToCore(isrStart, "isr", 4096, NULL, 20, NULL, 1); ulTaskNotifyTake(pdTRUE, 1000); if (!gt) { isrT = 0; return; }
    for (int i = 0; i < 1000 && isrSeen < 400; i++) vTaskDelay(5);
    if (isrSeen < 400) { Serial.printf("ERROR,the timer interrupt ran only %u times\n", (unsigned)isrSeen); gptimer_stop(gt); gptimer_disable(gt); gptimer_del_timer(gt); gt = NULL; isrT = 0; return; }
    isrBase = isrBase + isrMin - 20;                                     // time base: 20 us before the earliest entry, so that no later entry can fall before it
    nRt = 0; add('M', 20000, 1, cMlp); char e[12]; snprintf(e, sizeof e, "isr%u", (unsigned)T);
    fgLogMax = traceMax = 0; rtBegin(m); traffic(l, sec * 1000000); isrStat = false; const uint32_t sv = isrServed, lo = isrLost, mx = isrMax, lt = isrLate; const uint64_t su = isrSum; const uint32_t rf = fgCnt.refused;
    rtEnd(e, modeName[m], l, sec * 1000000, ldErr, ldBytes);
    gptimer_stop(gt); gptimer_disable(gt); gptimer_del_timer(gt); gt = NULL; isrT = 0;
    Serial.printf("I,%u,%s,%s,%u,%u,%u,%u,%u,%u,%u,%u\n", (unsigned)(cond - 1), modeName[m], l, (unsigned)T, (unsigned)sv, (unsigned)lo, (unsigned)mx, (unsigned)(sv ? su * 100 / sv : 0), (unsigned)lt, (unsigned)ldBytes, (unsigned)rf);
    vTaskDelay(20);
  }
}
// Chips differ in the shortest slice that they allow.
static void expSmin(uint32_t count, uint32_t ms) {
  const uint32_t keep = fgLim.sliceMin; if (!isFull) fillBench();
  for (uint32_t v : {300, 1000, 2000, 4000}) { fgLim.sliceMin = v; char e[20]; snprintf(e, sizeof e, "smin%u", (unsigned)v); appSet(); runSet(e, FG_SLICED, "upd", 10000, false);
    for (uint32_t s = 1; s <= count; s++) { makeSet(s); snprintf(e, sizeof e, "smin%u_%u", (unsigned)v, (unsigned)s); runSet(e, FG_SLICED, "upd", ms, false); } }
  fgLim.sliceMin = keep;
}
static void expSoak(uint32_t minutes) { for (uint32_t k = 0; k < minutes * 3; k++) { if (k) isFull = true; appSet(); runSet("soak", FG_SLICED, "upd+log+nvs", 20000, false); } }

/* ================= jobs that arrive at irregular times ================= */
// One hardware timer on core 1 plays the part of external events: two arrivals of a task are between T and 2 T apart, at any microsecond.
// Its interrupt handler is an ordinary one, so it cannot run during a stall and then reports the arrival late.
static gptimer_handle_t evT = NULL; static int64_t evBase; static int64_t evNext[FG_MAX_TASKS]; static uint32_t evRng = 1; static volatile bool evOn = false;
static inline uint32_t evRnd() { evRng ^= evRng << 13; evRng ^= evRng >> 17; evRng ^= evRng << 5; return evRng; }
static bool IRAM_ATTR onEvent(gptimer_handle_t t, const gptimer_alarm_event_data_t *, void *) {
  BaseType_t w = pdFALSE;
  while (evOn) {
    const int64_t now = esp_timer_get_time(); int64_t nx = INT64_MAX;
    for (int i = 0; i < nRt; i++) if (rt[i].sp) {
      if (evNext[i] <= now) {
        arrQ[i][arrN[i] % ARN] = evNext[i]; arrN[i] = arrN[i] + 1; fgRelease(i); vTaskNotifyGiveFromISR(rt[i].c0 ? hRt0[i] : hRt[i], &w);
        evNext[i] += rt[i].T + (uint32_t)(((uint64_t)(evRnd() >> 8) * rt[i].T) >> 24);
      }
      if (evNext[i] < nx) nx = evNext[i];
    }
    if (nx - esp_timer_get_time() < 12) continue;                        // the next one is near: wait here
    gptimer_alarm_config_t a = {}; a.alarm_count = (uint64_t)(nx - evBase); gptimer_set_alarm_action(t, &a);
    if (nx - esp_timer_get_time() > 2) break;
  }
  return w == pdTRUE;
}
static void evStartTask(void *) {                                        // runs on core 1, so the interrupt is served there
  gptimer_config_t c = {}; c.clk_src = GPTIMER_CLK_SRC_DEFAULT; c.direction = GPTIMER_COUNT_UP; c.resolution_hz = 1000000;
  gptimer_event_callbacks_t cb = {}; cb.on_alarm = onEvent; evOn = true;
  if (gptimer_new_timer(&c, &evT) != ESP_OK || gptimer_register_event_callbacks(evT, &cb, NULL) != ESP_OK || gptimer_enable(evT) != ESP_OK || gptimer_start(evT) != ESP_OK) { Serial.println("ERROR,event timer"); evT = NULL; }
  else {
    uint64_t k; portDISABLE_INTERRUPTS(); gptimer_get_raw_count(evT, &k); evBase = esp_timer_get_time() - (int64_t)k; portENABLE_INTERRUPTS();
    int64_t nx = INT64_MAX; const int64_t now = esp_timer_get_time() + 2000; for (int i = 0; i < nRt; i++) if (rt[i].sp) { evNext[i] = now + (uint32_t)(((uint64_t)(evRnd() >> 8) * rt[i].T) >> 24); if (evNext[i] < nx) nx = evNext[i]; }
    gptimer_alarm_config_t a = {}; a.alarm_count = (uint64_t)(nx - evBase); gptimer_set_alarm_action(evT, &a);
  }
  xTaskNotifyGive(hMain); vTaskDelete(NULL);
}
static void evBegin() { for (int i = 0; i < FG_MAX_TASKS; i++) arrN[i] = 0; ulTaskNotifyTake(pdTRUE, 0); xTaskCreatePinnedToCore(evStartTask, "ev", 4096, NULL, 20, NULL, 1); ulTaskNotifyTake(pdTRUE, 1000); vTaskDelay(20); }
static void evEnd() { if (!evT) return; evOn = false; gptimer_stop(evT); gptimer_disable(evT); gptimer_del_timer(evT); evT = NULL; }
static void sporLine() { Serial.printf("SPOR,%u", (unsigned)cond); for (int i = 0; i < nRt; i++) Serial.printf(",%d", (int)rt[i].sp); Serial.println(); }
static void makeSetS(uint32_t seed) {                                    // the random sets; every task is sporadic with probability 1/2, at least one is
  makeSet(seed); int n = 0; for (int i = 0; i < nRt; i++) { rt[i].sp = rnd() >> 7 & 1; n += rt[i].sp; } if (!n) rt[(rnd() >> 7) % nRt].sp = 1; evRng = seed * 2654435761u + 9;
}
static void appSetS() { appSet(); rt[1].sp = rt[2].sp = 1; evRng = 4711; }   // both networks run on demand
static void expSpor(uint32_t from, uint32_t count, uint32_t ms, uint32_t only) {
  if (!isFull) fillBench();
  rqUse(true);
  for (uint32_t s = from; s < from + count; s++) for (FgMode m : {FG_NATIVE, FG_GAP, FG_SLICED, FG_SERVER, FG_TOL}) { if (skip(m) || (only && m != (FgMode)(only - 1)) || (!only && m == FG_TOL)) continue; makeSetS(s); sporLine(); char e[16]; snprintf(e, sizeof e, "spo%u", (unsigned)s); runSet(e, m, "upd", ms, false); }
  rqUse(false);
}
static void expSporApp(uint32_t sec, uint32_t reps) {
  for (uint32_t q = 0; q < reps; q++) for (const char *l : {"none", "upd", "updblk", "upd+log+nvs"}) for (FgMode m : {FG_NATIVE, FG_IDLE, FG_GAP, FG_SERVER, FG_SLICED}) {
    if (skip(m) || (l[0] == 'n' && m != FG_NATIVE)) continue; appSetS(); sporLine(); runSet("spoapp", m, l, sec * 1000, false);
  }
}
/* ================= tasks on both cores ================= */
// Two cores that run at the same time slow each other down, because they share the internal memory. The bounds of the tasks have to cover this.
static float busyF = 0;
static void calibrate2() {
  calibrate(); if (busyF > 0) return;
  uint32_t t[2][2];                                                      // [core][other core busy]
  for (int c = 0; c < 2; c++) for (int o = 0; o < 2; o++) {
    nRt = 0; const uint32_t A = (uint32_t)(6000 * spinPerUs);
    for (int k = 0; k <= o; k++) { Rt &r = rt[nRt]; r = {}; r.kind = 'S'; r.T = r.D = 40000; r.arg = k ? 3 * A : A; r.c0 = k ? 1 - c : c; bound[nRt++] = 20000; }
    rtBegin(FG_NATIVE); const int64_t tEnd = statFrom + 40 * 40000; while (esp_timer_get_time() < tEnd) vTaskDelay(2);
    fgStop(); stopAll = true; statOn = false; while (running_ > 0) ulTaskNotifyTake(pdTRUE, 50);
    t[c][o] = rt[0].cmax;
  }
  const float f1 = (float)t[0][1] / 6000, f0 = (t[1][1] - 600.0f) / (6000 - 600); busyF = f1 > f0 ? f1 : f0;   // core 0 may start up to one tick phase before core 1
  Serial.printf("C2,core1,%u,%u,core0,%u,%u,factor,%.3f\n", (unsigned)t[0][0], (unsigned)t[0][1], (unsigned)t[1][0], (unsigned)t[1][1], busyF);
}
static void addS(uint32_t T, uint32_t c, uint8_t c0) { add('S', T, (uint32_t)(c * spinPerUs), c); rt[nRt - 1].c0 = c0; bound[nRt - 1] = withMargin((uint32_t)(c * busyF)); }
static void appSet2() { nRt = 0; add('P', 5000, 0, cPend); addS(10000, 2000, 1); add('M', 20000, 1, cMlp); rt[2].c0 = 1; add('F', 100000, 0, cCnnF); }
static void makeSet2(uint32_t seed) {                                    // 1 to 3 tasks per core
  rng = seed * 2654435761u + 77; for (int i = 0; i < 8; i++) rnd();
  static const uint32_t per[] = {2, 4, 5, 8, 10, 16, 20, 25, 40, 50, 80, 100};
  for (;;) {
    struct X { uint32_t T, c; uint8_t c0; } q[6]; int m = 0;
    for (int c0 = 0; c0 < 2; c0++) {
      const int n = 1 + rnd() % 3; float left = 0.1f + 0.5f * rndf(); const int b = m;
      for (int k = 0; k < n;) { const uint32_t x = per[rnd() % 12]; bool dup = false; for (int j = b; j < m; j++) dup |= q[j].T == x * 1000; if (dup) continue;
        const float nx = k == n - 1 ? 0 : left * powf(rndf(), 1.0f / (n - 1 - k)); uint32_t c = (left - nx) * x * 1000; left = nx; if (c < 100) c = 100; q[m++] = {x * 1000, c, (uint8_t)c0}; k++; }
    }
    for (int a = 1; a < m; a++) for (int b = a; b > 0 && q[b].T < q[b - 1].T; b--) std::swap(q[b], q[b - 1]);
    nRt = 0; for (int k = 0; k < m; k++) { addS(q[k].T, q[k].c, q[k].c0); }
    if (schedulable()) return;
  }
}
static void cores() { Serial.printf("CORES,%u", (unsigned)cond); for (int i = 0; i < nRt; i++) Serial.printf(",%d", rt[i].c0 ? 0 : 1); Serial.println(); }
static void expBoth(uint32_t sec, uint32_t reps) {
  for (uint32_t q = 0; q < reps; q++) {
    if (!q) { appSet2(); cores(); runSet("both", FG_NATIVE, "none", sec * 1000, false); }
    for (const char *l : {"upd", "updblk", "upd+log+nvs"}) for (FgMode m : {FG_NATIVE, FG_IDLE, FG_GAP, FG_SLICED}) { appSet2(); cores(); runSet("both", m, l, sec * 1000, false); }
  }
}
static void expRandom2(uint32_t from, uint32_t count, uint32_t ms, uint32_t only) {   // only: 0 all methods, else method number + 1
  if (!isFull) fillBench();
  rqUse(only);
  for (uint32_t s = from; s < from + count; s++) for (FgMode m : {FG_NATIVE, FG_GAP, FG_SLICED, FG_SERVER}) { if (only && m != (FgMode)(only - 1)) continue; makeSet2(s); cores(); char e[16]; snprintf(e, sizeof e, "two%u", (unsigned)s); runSet(e, m, "upd", ms, false); }
  rqUse(false);
}
#ifdef HARD
/* ================= resets through the reset line at any moment ================= */
// All sectors of the test area carry their number, a generation and a checksum. After a reset, only the sectors in work may be damaged.
static uint8_t *hb; static uint32_t recN = 0, genN = 1;
static void secFill(uint32_t s, uint32_t g) { memcpy(hb, wbuf, SEC); uint32_t *w = (uint32_t *)hb; w[0] = s; w[1] = g; for (int i = 2; i < 1023; i++) w[i] ^= g * 2654435761u; w[1023] = esp_rom_crc32_le(0, hb, SEC - 4); }
static bool secOk(uint32_t s) { if (esp_partition_read(bench, s * SEC, rbuf, SEC) != ESP_OK) return false; const uint32_t *w = (const uint32_t *)rbuf; return w[0] == s && w[1023] == esp_rom_crc32_le(0, rbuf, SEC - 4); }
static void hardCheck() {
  hb = (uint8_t *)heap_caps_malloc(SEC, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT); if (!hb) { Serial.println("ERROR,memory"); return; }
  Serial.printf("N,boot,reason,%d,sr1,%u,sr2,%u,resumed,%d,ms,%u\n", (int)esp_reset_reason(), (unsigned)bootSr1, (unsigned)bootSr2, (int)bootResumed, (unsigned)millis());
  Serial.printf("N,nvs,ctr,%u,fix,%u\n", (unsigned)nvsCtr, (unsigned)prefs.getUInt("fix", 0));
  if (prefs.getUInt("fix", 0) != 0xC0FFEE) prefs.putUInt("fix", 0xC0FFEE);
  File f = LittleFS.open("/hard.bin", "r"); uint32_t sz = f ? f.size() : 0, n = 0, bad = 0, first = 0, last = 0; uint32_t w[64];
  if (f) { while (f.read((uint8_t *)w, 256) == 256) { const bool ok = w[63] == esp_rom_crc32_le(0, (uint8_t *)w, 252) && (!n || w[0] == last + 1); if (!ok) bad++; else { if (!n) first = w[0]; last = w[0]; } n++; } f.close(); }
  Serial.printf("N,file,bytes,%u,records,%u,first,%u,last,%u,bad,%u\n", (unsigned)sz, (unsigned)n, (unsigned)first, (unsigned)last, (unsigned)bad);
  recN = last; if (sz > 40000 || bad) LittleFS.remove("/hard.bin");
  uint32_t lost = 0, a = 0, z = 0, ff = 0, again = 0, old = 0; String map = "N,map";   // map: first sector and generation of each run of sectors
  for (uint32_t s = 0; s < 256; s++) { const bool ok = secOk(s); const uint32_t g = ok ? ((uint32_t *)rbuf)[1] : 0;
    if (!s || g != old) { char q[20]; snprintf(q, sizeof q, ",%u:%x", (unsigned)s, (unsigned)g); map += q; if (map.length() > 180) { Serial.println(map); map = "N,map"; } } old = g;
    if (ok) continue;
    if (!lost++) a = s; z = s; uint32_t k = 0, ones = 0, pg = 0; for (uint32_t i = 0; i < SEC; i++) { k += rbuf[i] != 0xFF; ones += __builtin_popcount(rbuf[i]); if (i % 256 == 0) { bool ff1 = true; for (int q = 0; q < 256; q++) ff1 &= rbuf[i + q] == 0xFF; pg += ff1; } } if (!k) ff++;
    if (lost < 18) Serial.printf("N,sector,%u,bytes_not_blank,%u,ones,%u,blank_pages,%u\n", (unsigned)s, (unsigned)k, (unsigned)ones, (unsigned)pg);
    secFill(s, genN); if (esp_partition_erase_range(bench, s * SEC, SEC) != ESP_OK || esp_partition_write(bench, s * SEC, hb, SEC) != ESP_OK || !secOk(s)) again++;
  }
  Serial.println(map);
  Serial.printf("N,area,damaged,%u,from,%u,to,%u,blank,%u,not_repaired,%u,ms,%u\n", (unsigned)lost, (unsigned)a, (unsigned)z, (unsigned)ff, (unsigned)again, (unsigned)millis());
}
static void expHardS(uint32_t slices, uint32_t block) {                   // leaves an erase suspended and waits for the reset
  const uint32_t size = block ? 65536 : SEC; uint32_t s = esp_random() % 256; if (block) s &= ~15u; const uint32_t n = 1 + esp_random() % slices; bool fin;
  Serial.printf("S,%u,%u\n", (unsigned)s, (unsigned)n);
  const esp_err_t e = fgEraseLeave(esp_flash_default_chip, bench->address + s * SEC, 300, n, &fin, size);
  Serial.println("GO"); Serial.printf("SUSP,%u,%u,%d,%d,sr2,%u\n", (unsigned)s, (unsigned)n, (int)e, (int)fin, (unsigned)sr2Now());
  for (;;) vTaskDelay(100);
}
static void expHard(uint32_t mode, uint32_t block) {                     // runs until the reset
#if CONFIG_IDF_TARGET_ESP32S3
  cPend = 31; cMlp = 691; cCnnF = 14158;
#else
  cPend = 34; cMlp = 1128; cCnnF = 21791;
#endif
  logFile = LittleFS.open("/hard.bin", "a"); appSet(); fgLogMax = traceMax = 0; rtBegin((FgMode)mode);
  uint32_t s = esp_random() % 256; if (block) s &= ~15u; genN = esp_random() | 1; int64_t next = esp_timer_get_time() + 20000; Serial.println("GO");
  for (uint32_t n = 0;; n++) {
    if (!block || s % 16 == 0) Serial.printf("S,%u,%x\n", (unsigned)s, (unsigned)genN);
    if (block && s % 16 == 0 && esp_partition_erase_range(bench, s * SEC, 16 * SEC) != ESP_OK) Serial.println("ERROR,erase");
    if (!block && esp_partition_erase_range(bench, s * SEC, SEC) != ESP_OK) Serial.println("ERROR,erase");
    secFill(s, genN); Serial.printf("W,%u\n", (unsigned)s); if (esp_partition_write(bench, s * SEC, hb, SEC) != ESP_OK) Serial.println("ERROR,write"); Serial.printf("D,%u\n", (unsigned)s);
    s = (s + 1) % 256; if (n % 8 == 7) vTaskDelay(1);
    if (esp_timer_get_time() >= next) {
      next += 100000; uint32_t w[64]; memcpy(w, wbuf, 256); w[0] = ++recN; w[63] = esp_rom_crc32_le(0, (uint8_t *)w, 252);
      if (logFile.write((uint8_t *)w, 256) != 256) Serial.println("ERROR,file"); logFile.flush(); const bool ok = prefs.putUInt("ctr", ++nvsCtr) == 4;
      Serial.printf("V,%u,%u,%d\n", (unsigned)nvsCtr, (unsigned)recN, (int)ok);
    }
  }
}
#endif
/* ================= the chip ================= */
static void printMeta() {
  uint32_t id = 0; esp_flash_read_id(NULL, &id);
  Serial.printf("META,chip,%s,rev,%d,cores,%d,cpu_mhz,%u,sdk,%s,arduino,%d.%d.%d,core0,%d\n", ESP.getChipModel(), (int)ESP.getChipRevision(), (int)ESP.getChipCores(), (unsigned)getCpuFrequencyMhz(), ESP.getSdkVersion(), ESP_ARDUINO_VERSION_MAJOR, ESP_ARDUINO_VERSION_MINOR, ESP_ARDUINO_VERSION_PATCH, xPortGetCoreID());
  Serial.printf("META,flash_id,0x%06X,flash_bytes,%u,flash_hz,%u,mode,%d,psram,%u,heap,%u,temp,%.1f\n", (unsigned)id, (unsigned)ESP.getFlashChipSize(), (unsigned)ESP.getFlashChipSpeed(), (int)esp_flash_default_chip->read_mode, (unsigned)ESP.getPsramSize(), (unsigned)ESP.getFreeHeap(), temperatureRead());
  Serial.printf("META,limits,%u,%u,%u,%u,%u,%u,%u,%u,%u,early,%u,sectorOnly,%u,noKick,%u\n", (unsigned)fgLim.startDelay, (unsigned)fgLim.startIdle, (unsigned)fgLim.readBase, (unsigned)fgLim.readPerKB, (unsigned)fgLim.writeBase, (unsigned)fgLim.writePerPage, (unsigned)fgLim.eraseMax, (unsigned)fgLim.suspend, (unsigned)fgLim.sliceMin, (unsigned)fgLim.early, (unsigned)fgLim.sectorOnly, (unsigned)fgLim.noKick);
}
static void printChip() {
  uint8_t v[4] = {}; esp_err_t e = fgCommand(esp_flash_default_chip, 0x05, 0, 0, 0, v, 1); uint8_t s1 = v[0]; fgCommand(esp_flash_default_chip, 0x35, 0, 0, 0, v, 1);
  Serial.printf("CHIP,err,%d,sr1,0x%02X,sr2,0x%02X\n", (int)e, s1, v[0]);
  for (uint32_t a = 0; a < 128; a += 4) { memset(v, 0, 4); fgCommand(esp_flash_default_chip, 0x5A, a, 24, 8, v, 4); if (a % 16 == 0) Serial.printf("%sSFDP,%02X", a ? "\n" : "", (unsigned)a); Serial.printf(",%02X%02X%02X%02X", v[0], v[1], v[2], v[3]); }
  Serial.println();
  for (int i = 0; i < 20; i++) { const int64_t a = esp_timer_get_time(); volatile int32_t x = fgSlack(a); (void)x; const int64_t b = esp_timer_get_time(); if (i > 15) Serial.printf("GATECOST,%d\n", (int)(b - a)); }
}
static void stopWith(const char *m) { for (;;) { Serial.printf("ERROR,%s\n", m); vTaskDelay(3000); } }

static void mainTask(void *) {
  esp_task_wdt_config_t w = {}; w.timeout_ms = 60000; w.idle_core_mask = 0; w.trigger_panic = false; esp_task_wdt_reconfigure(&w);
  bench = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_1, NULL);
  if (!bench) stopWith("partition app1 not found");
  const uint32_t caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
  wbuf = (uint8_t *)heap_caps_malloc(SEC, caps); rbuf = (uint8_t *)heap_caps_malloc(SEC, caps); fgLog = (FgOp *)heap_caps_malloc(1200 * sizeof(FgOp), caps); trace = (uint32_t *)heap_caps_malloc(4000 * 4, caps);
  if (!wbuf || !rbuf || !fgLog || !trace) stopWith("not enough RAM");
  randomSeed(1); for (uint32_t i = 0; i < SEC; i++) wbuf[i] = (uint8_t)random(256);
  if (!prefs.begin("flashgate", false)) stopWith("NVS did not open");
  nvsCtr = prefs.getUInt("ctr", 0);
#ifdef HARD
  if (!LittleFS.begin(false, "/littlefs", 5, "lfs")) Serial.println("N,fs,did not mount");
#endif
  if (!LittleFS.begin(true, "/littlefs", 5, "lfs")) stopWith("LittleFS did not mount");
  fgInit();
#ifdef HARD
  hardCheck();
#endif
  if (cr.magic == CRASH) crashCheck();
  else if (bootResumed) Serial.println("NOTE,an erase was still suspended after the reset");
  for (int i = 0; i < FG_MAX_TASKS; i++) xTaskCreatePinnedToCore(rtTask, "rt", 4096, (void *)(intptr_t)i, 15 - i, &hRt[i], 1);
  xTaskCreatePinnedToCore(witnessTask, "witness", 4096, NULL, 10, &hWit, 1);
#ifdef HARD
  uint32_t bad = 0, badC = 0;
#else
  uint32_t bad = 0; for (int t = 0; t < NN_NT; t++) bad += mlp(NN_TX + t * 64) != NN_TREF[t];
  uint32_t badC = 0; for (int t = 0; t < CN_NT; t++) { memcpy(cimg, CN_TX + t * 784, 784); badC += cnn(cimg, cnnFlash) != CN_TREF[t]; }
#endif
  char line[96]; uint32_t n = 0;
  for (uint32_t t = 0;; t++) {
    if (t % 200 == 0) Serial.println("READY");
    vTaskDelay(20);
    bool got = false;
    while (Serial.available()) { const char c = Serial.read(); if (c == '\n') { line[n] = 0; n = 0; got = true; break; } if (c >= ' ' && n < sizeof line - 1) line[n++] = c; }
    if (!got) continue;
    char cmd[16] = ""; uint32_t a[12] = {}; sscanf(line, "%15s %u %u %u %u %u %u %u %u %u %u %u %u", cmd, &a[0], &a[1], &a[2], &a[3], &a[4], &a[5], &a[6], &a[7], &a[8], &a[9], &a[10], &a[11]);
    Serial.printf("RUN,%s,uptime_ms,%u,version,5.33\n", line, (unsigned)millis()); printMeta();
    Serial.printf("MODEL,mlp,%d,differ,%u,cnn,%d,differ,%u\n", NN_NT, (unsigned)bad, CN_NT, (unsigned)badC);
    Serial.println("HEAD,T,cond,exp,mode,load,task,kind,T_us,D_us,C_us,bound_us,jobs,missed,unfinished,worst_us,mean_us,p99_us,cmax_us,longest_miss_run,early,wrong_labels");
    Serial.println("HEAD,S,cond,exp,mode,load,dur_ms,reads,writes,erases,slices,bytes_written,load_bytes,load_errors,refused,errors,over_limit,max_call_us,max_wait_us,max_decide_us,wait_ms,erase_active_ms");
    if (!strcmp(cmd, "chip")) printChip();
    else if (!strcmp(cmd, "limits")) { fgLim.startDelay = a[0]; fgLim.startIdle = a[1]; fgLim.readBase = a[2]; fgLim.readPerKB = a[3]; fgLim.writeBase = a[4]; fgLim.writePerPage = a[5]; fgLim.eraseMax = a[6]; fgLim.suspend = a[7]; fgLim.sliceMin = a[8]; fgLim.early = a[9]; fgLim.sectorOnly = a[10]; fgLim.noKick = a[11]; prefs.putBytes("lim", &fgLim, sizeof fgLim); printMeta(); }
    else if (!strcmp(cmd, "single")) expSingle(a[0]);
    else if (!strcmp(cmd, "delay")) expDelay(a[0]);
    else if (!strcmp(cmd, "after")) expAfter(a[0], a[1]);
    else if (!strcmp(cmd, "slices")) expSlices(a[0]);
    else if (!strcmp(cmd, "wear")) expWear(a[0]);
    else if (!strcmp(cmd, "short")) expShort(a[0], a[1]);
    else if (!strcmp(cmd, "pattern")) expPattern(a[0]);
    else if (!strcmp(cmd, "cost")) expCost();
    else if (!strcmp(cmd, "late")) { calibrate(); expLate(a[0]); }
    else if (!strcmp(cmd, "early")) { calibrate(); expEarly(a[0]); }
    else if (!strcmp(cmd, "keep")) expKeep();
    else if (!strcmp(cmd, "isr")) { calibrate(); expIsr(a[0]); }
    else if (!strcmp(cmd, "smin")) { calibrate(); expSmin(a[0], a[1]); }
    else if (!strcmp(cmd, "miss")) expMiss(a[0]);
    else if (!strcmp(cmd, "wear2")) expWear2(a[0]);
    else if (!strcmp(cmd, "crash")) expCrash(a[0], 4096);
    else if (!strcmp(cmd, "crashb")) expCrash(a[0], 65536);
    else if (!strcmp(cmd, "bslices")) expBlockSlices(a[0]);
    else if (!strcmp(cmd, "blk")) { calibrate(); expBlk(a[0]); }
    else if (!strcmp(cmd, "calib")) calibrate();
    else if (!strcmp(cmd, "mlp")) { calibrate(); expSingleTask(a[0]); }
    else if (!strcmp(cmd, "app")) { calibrate(); expApp(a[0], a[1]); }
    else if (!strcmp(cmd, "random")) { calibrate(); expRandom(a[0], a[1], a[2], a[3]); }
    else if (!strcmp(cmd, "randd")) { calibrate(); expRandomD(a[0], a[1], a[2], a[3]); }
    else if (!strcmp(cmd, "randt")) { calibrate(); expRandomT(a[0], a[1], a[2]); }
    else if (!strcmp(cmd, "prog")) { calibrate(); expProg(a[0]); }
    else if (!strcmp(cmd, "both")) { calibrate2(); expBoth(a[0], a[1]); }
    else if (!strcmp(cmd, "random2")) { calibrate2(); expRandom2(a[0], a[1], a[2], a[3]); }
    else if (!strcmp(cmd, "spor")) { calibrate(); expSpor(a[0], a[1], a[2], a[3]); }
    else if (!strcmp(cmd, "mr")) { calibrate(); expMainR(a[0], a[1], a[2]); }
    else if (!strcmp(cmd, "md")) { calibrate(); expMainD(a[0]); }
    else if (!strcmp(cmd, "mapp")) { calibrate(); expMainApp(a[0], a[1]); }
    else if (!strcmp(cmd, "mm")) { calibrate(); expMin(a[0]); }
    else if (!strcmp(cmd, "tol")) { calibrate(); expTol(a[0], a[1]); }
    else if (!strcmp(cmd, "sporapp")) { calibrate(); expSporApp(a[0], a[1]); }
    else if (!strcmp(cmd, "xapp")) { calibrate(); expMapApp(a[0], a[1]); }
#ifdef HARD
    else if (!strcmp(cmd, "hard")) expHard(a[0], a[1]);
    else if (!strcmp(cmd, "hards")) expHardS(a[0], a[1]);
#endif
    else if (!strcmp(cmd, "srv")) { calibrate(); expSrv(a[0]); }
    else if (!strcmp(cmd, "dl")) { calibrate(); expDl(a[0]); }
    else if (!strcmp(cmd, "ctrl")) { calibrate(); expCtrl(a[0]); }
    else if (!strcmp(cmd, "sens")) { calibrate(); expSens(a[0], a[1], a[2]); }
    else if (!strcmp(cmd, "soak")) { calibrate(); expSoak(a[0]); }
    else if (!strcmp(cmd, "serve")) netServe(a[0], a[1], a[2]);
    else if (!strcmp(cmd, "ota")) { calibrate(); netOta(a[0], a[1]); }
    else Serial.println("ERROR,unknown command");
    Serial.printf("META,heap,%u,temp,%.1f\n", (unsigned)ESP.getFreeHeap(), temperatureRead());
    Serial.println("END"); t = 0;
  }
}
void setup() {
  Serial.setTxBufferSize(4096); 
#ifdef HARD
  Serial.begin(115200); delay(20);
#else
  Serial.begin(460800); delay(500);
#endif
  Serial.println("\nSTART,FlashGate,5.33");
  bootSr1 = sr1Now(); bootSr2 = sr2Now();                                // an erase that was suspended when the chip restarted is finished before any other flash work
  if (bootSr2 & 0x80) { fgEraseFinish(esp_flash_default_chip); bootResumed = true; }
  Preferences p; if (p.begin("flashgate", true)) { if (p.getBytesLength("lim") == sizeof fgLim) p.getBytes("lim", &fgLim, sizeof fgLim); p.end(); }
  xTaskCreatePinnedToCore(mainTask, "main0", 12288, NULL, 2, &hMain, 0);
}
void loop() { vTaskDelay(1000); }
