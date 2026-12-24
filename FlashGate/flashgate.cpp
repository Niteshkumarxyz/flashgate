#include "esp_private/crosscore_int.h"
#include <math.h>
#include "flashgate.h"
#include "esp_timer.h"
#include "esp_private/spi_flash_os.h"
#include "spi_flash_chip_driver.h"
#include "freertos/semphr.h"
#include "esp_cpu.h"

FgLimits fgLim;
volatile FgCount fgCnt;
volatile FgMode fgMode = FG_NATIVE;
FgOp *fgLog = NULL; uint32_t fgLogMax = 0; volatile uint32_t fgLogN = 0; int64_t fgLogZero = 0; volatile bool fgLogRing = false, fgLogFrozen = false; static int64_t lastDec = 0; static uint32_t lastGot = 0;

static FgTask tk[FG_MAX_TASKS]; static int nTk = 0;
static volatile uint32_t doneCnt[FG_MAX_TASKS], relCnt[FG_MAX_TASKS]; static volatile int64_t arrived[FG_MAX_TASKS];   // sporadic tasks: number of arrivals, time of the last one
static volatile bool running = false; static int64_t t0 = 0;
static SemaphoreHandle_t lockM, wakeS;
static volatile bool waiting = false;
static volatile int64_t lastEnd = 0, pieceFrom = 0; static volatile bool pieceOn = false;

void fgInit() { if (!lockM) { lockM = xSemaphoreCreateRecursiveMutex(); wakeS = xSemaphoreCreateBinary(); } }
void fgTasks(const FgTask *t, int n) { for (int i = 0; i < n; i++) { tk[i] = t[i]; doneCnt[i] = relCnt[i] = 0; arrived[i] = -(int64_t)1000000000; } nTk = n; }
void fgOffset(int i, int32_t O) { tk[i].O = O; }
// The SDK driver sleeps for two ticks before an operation when the flash was in use for 10 ms without a pause of 2 ms.
// That sleep would come between the decision of the gate and the stall, so the gated modes switch it off.
static esp_err_t IRAM_ATTR noYield(void *, uint32_t, uint32_t *) { return ESP_ERR_TIMEOUT; }
static const esp_flash_os_functions_t *sdkOs = NULL; static DRAM_ATTR esp_flash_os_functions_t gateOs;
void fgStart(int64_t t) {
  if (!sdkOs) { sdkOs = esp_flash_default_chip->os_func; gateOs = *sdkOs; gateOs.check_yield = noYield; }
  esp_flash_default_chip->os_func = fgMode == FG_NATIVE ? sdkOs : &gateOs;
  t0 = t; running = true;
}
void fgStop() { running = false; if (sdkOs) esp_flash_default_chip->os_func = sdkOs; xSemaphoreGive(wakeS); }
void fgResetCounters() { memset((void *)&fgCnt, 0, sizeof fgCnt); }
uint32_t fgDone(int i) { return doneCnt[i]; }
void IRAM_ATTR fgJobsDoneISR(int i, uint32_t n) { doneCnt[i] = n; if (waiting) { waiting = false; BaseType_t w = pdFALSE; xSemaphoreGiveFromISR(wakeS, &w); if (w) portYIELD_FROM_ISR(); } }
// An interrupt that waits during a stall reports an arrival late. So an arrival that is seen during a piece or directly after it counts from the decision for this piece.
void IRAM_ATTR fgRelease(int i) { const int64_t now = esp_timer_get_time(); const int64_t a = pieceOn || now - lastEnd < 100 ? pieceFrom : now; relCnt[i] = relCnt[i] + 1; arrived[i] = a; }   // the counter first: a test in between then sees an overdue job and refuses
void IRAM_ATTR fgJobDone(int i) { doneCnt[i] = doneCnt[i] + 1; if (waiting) { waiting = false; xSemaphoreGive(wakeS); } }

// Slack of a fixed-priority task set: for each task, the time up to its next deadline minus all work of its own and
// higher priority that is waiting or will be released before that deadline. A job that has begun counts in full.
int32_t fgSlack(int64_t now) {
  int32_t next[FG_MAX_TASKS], due[FG_MAX_TASKS]; int32_t pend[FG_MAX_TASKS];
  for (int i = 0; i < nTk; i++) {
    if (tk[i].sp) {                                                      // the next job can arrive as soon as T has passed since the last arrival
      uint32_t n; int64_t a; do { n = relCnt[i]; a = arrived[i]; } while (n != relCnt[i]);
      const int32_t p = (int32_t)(n - doneCnt[i]), age = now - a > 1000000000 ? 1000000000 : (int32_t)(now - a); pend[i] = p > 0 ? p : 0;
      next[i] = (int32_t)tk[i].T - age; if (next[i] < 0) next[i] = 0;
      due[i] = pend[i] ? (int32_t)tk[i].D - age - (pend[i] - 1) * (int32_t)tk[i].T : next[i] + (int32_t)tk[i].D; continue;
    }
    const int64_t rel = now - t0 - tk[i].O;
    const int64_t released = rel < 0 ? 0 : rel / tk[i].T + 1;
    const int64_t d = doneCnt[i];
    pend[i] = released > d ? (int32_t)(released - d) : 0;
    const int64_t k = released > d ? released : d;                       // index of the next job to be released
    next[i] = (int32_t)(k * tk[i].T - rel);
    due[i] = pend[i] ? (int32_t)(d * tk[i].T + tk[i].D - rel) : next[i] + (int32_t)tk[i].D;
  }
  int32_t best = INT32_MAX;
  for (int i = 0; i < nTk; i++) {
    int32_t w = (pend[i] ? pend[i] : 1) * (int32_t)tk[i].C;
    for (int j = 0; j < i; j++) if (tk[j].c0 == tk[i].c0) {              // only tasks of the same core compete
      w += pend[j] * (int32_t)tk[j].C;
      const int32_t until = due[i] + (int32_t)fgLim.early;               // jobs that can begin before the deadline of task i
      if (until > next[j]) w += ((until - next[j] - 1) / (int32_t)tk[j].T + 1) * (int32_t)tk[j].C;
    }
    if (due[i] - w < best) best = due[i] - w;
  }
  return best;
}
static bool coreIdle(int64_t now) {
  for (int i = 0; i < nTk; i++) { if (tk[i].sp) { if ((int32_t)(relCnt[i] - doneCnt[i]) > 0) return false; continue; } const int64_t rel = now - t0 - tk[i].O; if ((rel < 0 ? 0 : rel / tk[i].T + 1) > (int64_t)doneCnt[i]) return false; }
  return true;
}
// Time up to the next release when core 1 has nothing to do, else 0.
static int32_t gapLeft(int64_t now) {
  int32_t best = INT32_MAX;
  for (int i = 0; i < nTk; i++) {
    if (tk[i].sp) { if ((int32_t)(relCnt[i] - doneCnt[i]) > 0) return 0; const int64_t n = arrived[i] + tk[i].T - now; if (n <= 0) return 0; if (n < best) best = (int32_t)n; continue; }
    const int64_t rel = now - t0 - tk[i].O; if (rel < 0) return 0;
    const int64_t released = rel / tk[i].T + 1, d = doneCnt[i];
    if (released > d) return 0;
    const int32_t n = (int32_t)(d * tk[i].T - rel); if (n < best) best = n;
  }
  return best;
}
// The offline method: flash pieces as a sporadic task of the highest priority. Takes the pair with the best update rate that keeps all deadlines.
static uint32_t srvE = 0, srvP = 0; static int64_t srvLast = 0;
static bool srvFits(uint32_t e, uint32_t P) {
  for (int i = 0; i < nTk; i++) {
    uint32_t R = tk[i].C + e, p = 0;
    while (R != p && R <= tk[i].D) { p = R; R = tk[i].C + (p + P - 1) / P * e; for (int j = 0; j < i; j++) if (tk[j].c0 == tk[i].c0) R += (p + fgLim.early + tk[j].T - 1) / tk[j].T * tk[j].C; }
    if (R > tk[i].D) return false;
  }
  return true;
}
bool fgServer(uint32_t eraseUs, uint32_t *len, uint32_t *dist) {
  const uint32_t a = fgLim.sliceMin + fgLim.suspend, b = fgLim.writeBase + fgLim.writePerPage; float best = 1e30f; srvE = srvP = 0; srvLast = 0;
  for (float x = a > b ? a : b; x < fgLim.eraseMax + fgLim.suspend; x *= 1.05f) {
    const uint32_t q = (uint32_t)x, e = q + fgLim.startDelay; if (!srvFits(e, 1000000)) break;
    uint32_t lo = e, hi = 1000000; while (hi - lo > 1) { const uint32_t m = (lo + hi) / 2; if (srvFits(e, m)) hi = m; else lo = m; } if (srvFits(e, lo)) hi = lo;
    uint32_t pg = (q - fgLim.writeBase) / fgLim.writePerPage; if (pg > 16) pg = 16;
    const float t = (ceilf((float)eraseUs / (float)(q - fgLim.suspend)) + ceilf(16.0f / pg)) * hi; if (t < best) { best = t; srvE = q; srvP = hi; }
  }
  *len = srvE; *dist = srvP; return srvE > 0;
}
// Limited preemption: the block starts while no job is open. For every task, the best instant up to its deadline counts.
static int32_t tolE = 0;
int32_t fgTolerance() {
  int32_t best = INT32_MAX; const int32_t J = (int32_t)fgLim.early;
  for (int i = 0; i < nTk; i++) {
    int32_t m = INT32_MIN;
    for (int q = -1; q < i; q++) { if (q >= 0 && tk[q].c0 != tk[i].c0) continue;
      for (int32_t k = 1;; k++) {
        const int32_t t = q < 0 ? (int32_t)tk[i].D : k * (int32_t)tk[q].T - J; if (q >= 0 && t > (int32_t)tk[i].D) break;
        if (t > 0) { int32_t v = t - (int32_t)tk[i].C; for (int j = 0; j < i; j++) if (tk[j].c0 == tk[i].c0) v -= (t + J + (int32_t)tk[j].T - 1) / (int32_t)tk[j].T * (int32_t)tk[j].C; if (v > m) m = v; }
        if (q < 0) break;
      } }
    if (m < best) best = m;
  }
  return tolE = best;
}
static uint32_t startCost(int64_t now) { return now - lastEnd < 3000 ? fgLim.startDelay : fgLim.startIdle; }

// Waits until core 1 can take a stall of at least minUs. Returns the length that is allowed, at most maxUs, or 0 after a timeout.
// On success the caller runs at the highest priority, so nothing on this core can come between the decision and the operation.
static UBaseType_t savedPrio;
static uint32_t gateEnter(uint32_t minUs, uint32_t maxUs) {
  const int64_t a = esp_timer_get_time();
  savedPrio = uxTaskPriorityGet(NULL);
  uint32_t got = 0;
  while (running) {
    vTaskPrioritySet(NULL, configMAX_PRIORITIES - 1);
    waiting = true;                                                       // before the test, so that no end of a job can be overlooked
    const int64_t now = esp_timer_get_time();
    if (fgMode == FG_IDLE) { if (coreIdle(now)) got = maxUs; }
    else if (fgMode == FG_FIXED) got = maxUs < fgLim.fixedUs ? maxUs : fgLim.fixedUs;
    else if (fgMode == FG_SERVER) { if (srvE >= minUs && now - srvLast >= srvP) { got = maxUs < srvE ? maxUs : srvE; srvLast = now; } }
    else {
      const int32_t s = (fgMode == FG_GAP ? gapLeft(now) : fgMode == FG_TOL ? (coreIdle(now) ? tolE : 0) : fgSlack(now)) - (int32_t)startCost(now);
      if (s >= (int32_t)minUs) got = (uint32_t)s < maxUs ? (uint32_t)s : maxUs;
    }
    const uint32_t dec = (uint32_t)(esp_timer_get_time() - now); if (dec > fgCnt.maxDecide) fgCnt.maxDecide = dec;
    if (got) { waiting = false; lastDec = now; lastGot = got; pieceFrom = now; pieceOn = true; break; }
    vTaskPrioritySet(NULL, savedPrio);
    if (fgMode == FG_SERVER && srvE) {                                   // sleeps, then waits for the exact time at the priority of the caller
      static int64_t slept = 0; int64_t left = srvLast + srvP - esp_timer_get_time();
      if (left > 1000) { vTaskDelay(left / 1000); slept = esp_timer_get_time(); } else if (esp_timer_get_time() - slept > 300000) { vTaskDelay(1); slept = esp_timer_get_time(); }
      while (running && esp_timer_get_time() < srvLast + srvP) taskYIELD();
    } else xSemaphoreTake(wakeS, 1);
    if (esp_timer_get_time() - a > 1000000) { fgCnt.refused = fgCnt.refused + 1; return 0; }
  }
  if (!running) { vTaskPrioritySet(NULL, configMAX_PRIORITIES - 1); got = maxUs; }
  const uint32_t w = (uint32_t)(esp_timer_get_time() - a);
  if (w > fgCnt.maxWait) fgCnt.maxWait = w;
  fgCnt.sumWait = fgCnt.sumWait + w;
  return got;
}
static void gateExit();
void fgCost(uint32_t *slackCyc, uint32_t *doneCyc, uint32_t *gateCyc) {     // the caller has declared tasks with long periods
  const FgMode m = fgMode; const bool r = running; const int64_t z = t0; fgMode = FG_SLICED; t0 = esp_timer_get_time() - 100; running = true;
  for (int i = 0; i < nTk; i++) doneCnt[i] = 1;
  volatile int32_t x; uint32_t a = esp_cpu_get_cycle_count(); for (int i = 0; i < 200; i++) x = fgSlack(esp_timer_get_time()); (void)x; *slackCyc = (esp_cpu_get_cycle_count() - a) / 200;
  a = esp_cpu_get_cycle_count(); for (int i = 0; i < 200; i++) { doneCnt[0] = 0; fgJobDone(0); } *doneCyc = (esp_cpu_get_cycle_count() - a) / 200;
  a = esp_cpu_get_cycle_count(); for (int i = 0; i < 200; i++) { gateEnter(100, 1000); gateExit(); } *gateCyc = (esp_cpu_get_cycle_count() - a) / 200;
  running = r; fgMode = m; t0 = z;
}
// During an operation core 0 only collects its ticks and counts them afterwards. If core 1 continues before that, it misses jobs that
// were released during the stall and starts them at its next tick. So core 1 is asked to schedule again once the ticks are counted.
static void gateExit() { if (running && !fgLim.noKick) esp_crosscore_int_send_yield(1); lastEnd = esp_timer_get_time(); pieceOn = false; vTaskPrioritySet(NULL, savedPrio); if (fgMode == FG_FIXED && running) vTaskDelay(1); }

static void note(char kind, int64_t a, uint32_t len) {
  const uint32_t d = (uint32_t)(esp_timer_get_time() - a);
  if (d > fgCnt.maxHold) fgCnt.maxHold = d;
  fgCnt.sumHold = fgCnt.sumHold + d; fgCnt.pieces = fgCnt.pieces + 1;
  if (fgLogMax && (fgLogRing ? !fgLogFrozen : fgLogN < fgLogMax)) { FgOp &o = fgLog[fgLogN % fgLogMax]; o.dec = (int32_t)(lastDec - fgLogZero); o.got = lastGot; o.t = (int32_t)(a - fgLogZero); o.dur = d; o.len = len; o.kind = kind; fgLogN = fgLogN + 1; }
}

/* ---------- raw commands and sliced erase ---------- */
static inline __attribute__((always_inline)) esp_err_t cmdI(esp_flash_t *chip, uint8_t cmd, uint32_t addr, uint8_t addrBits, uint8_t dummyBits, uint8_t *in, uint8_t inLen) {
  spi_flash_trans_t t;
  t.mosi_len = 0; t.miso_len = inLen; t.address_bitlen = addrBits; t.address = addr; t.mosi_data = NULL; t.miso_data = in;
  t.flags = 0; t.command = cmd; t.dummy_bitlen = dummyBits; t.io_mode = 0;
  return chip->host->driver->common_command(chip->host, &t);
}
static esp_err_t IRAM_ATTR __attribute__((noinline)) command(esp_flash_t *chip, uint8_t cmd, uint32_t addr, uint8_t addrBits, uint8_t dummyBits, uint8_t *in, uint8_t inLen) {
  esp_err_t e = chip->os_func->start(chip->os_func_data, 0);
  if (e != ESP_OK) return e;
  chip->host->driver->dev_config(chip->host);
  e = cmdI(chip, cmd, addr, addrBits, dummyBits, in, inLen);
  chip->os_func->end(chip->os_func_data);
  return e;
}
esp_err_t fgCommand(esp_flash_t *chip, uint8_t cmd, uint32_t addr, uint8_t ab, uint8_t db, uint8_t *in, uint8_t inLen) { return command(chip, cmd, addr, ab, db, in, inLen); }

// Runs one slice. first: sends the erase command, else resumes. On return *finished tells whether the erase has ended.
static esp_err_t IRAM_ATTR __attribute__((noinline)) slice(esp_flash_t *chip, uint32_t addr, uint32_t size, uint32_t lenUs, bool first, bool *finished, uint32_t *activeUs, uint32_t *suspendUs, bool *odd) {
  esp_err_t e = chip->os_func->start(chip->os_func_data, 0);
  if (e != ESP_OK) return e;
  auto *h = chip->host; auto *d = h->driver;
  d->dev_config(h);
  uint8_t sr = 0; *finished = false; *suspendUs = 0; *odd = false;
  if (first) {
    e = chip->chip_drv->set_chip_write_protect(chip, false);
    if (e == ESP_OK) { if (size == 65536) d->erase_block(h, addr); else d->erase_sector(h, addr); }
  } else e = cmdI(chip, 0x7A, 0, 0, 0, NULL, 0);                         // resume
  const int64_t a = esp_timer_get_time();
  int64_t now = a;
  if (e == ESP_OK) {
    for (;;) {
      d->read_status(h, &sr); now = esp_timer_get_time();
      if (!(sr & 1)) { *finished = true; break; }
      if (now - a >= lenUs) break;
      esp_rom_delay_us(5);
    }
    if (!*finished) {
      const int64_t b = now;
      e = cmdI(chip, 0x75, 0, 0, 0, NULL, 0);                            // suspend
      do { d->read_status(h, &sr); now = esp_timer_get_time(); } while ((sr & 1) && now - b < 60000);
      *suspendUs = (uint32_t)(now - b);
      uint8_t s2 = 0; cmdI(chip, 0x35, 0, 0, 0, &s2, 1);
      if (sr & 1) e = ESP_ERR_TIMEOUT;                                   // the chip ignored the command and is still busy
      else if (!(s2 & 0x80)) { *finished = true; if (*suspendUs > 1000) *odd = true; }   // ended before the suspend took effect
    }
  }
  *activeUs = (uint32_t)(now - a);
  if (*finished) d->flush_cache(h, addr, size);
  chip->os_func->end(chip->os_func_data);
  return e;
}

int64_t IRAM_ATTR __attribute__((noinline)) fgStall(uint32_t us, bool kick) {
  esp_flash_t *chip = esp_flash_default_chip; if (chip->os_func->start(chip->os_func_data, 0) != ESP_OK) return 0;
  esp_rom_delay_us(us); const int64_t b = esp_timer_get_time(); chip->os_func->end(chip->os_func_data);
  if (kick) esp_crosscore_int_send_yield(1);
  return b;
}
esp_err_t fgEraseSector(esp_flash_t *chip, uint32_t addr, uint32_t sliceUs, uint32_t pauseUs, FgErase *info) { return fgEraseUnit(chip, addr, 4096, sliceUs, pauseUs, info); }
esp_err_t fgEraseUnit(esp_flash_t *chip, uint32_t addr, uint32_t size, uint32_t sliceUs, uint32_t pauseUs, FgErase *info) {
  bool fin = false, first = true, odd = false; uint32_t act = 0, sus = 0; esp_err_t e = ESP_OK;
  FgErase r = {};
  while (!fin) {
    uint32_t len = sliceUs;
    if (!sliceUs) {
      const uint32_t min = fgMode == FG_WHOLE ? fgLim.eraseMax : fgLim.sliceMin + fgLim.suspend;
      len = gateEnter(min, (size == 65536 ? 400000 : fgLim.eraseMax) + fgLim.suspend);
      if (!len) { if (first) return ESP_ERR_TIMEOUT; continue; }         // a started erase is always finished
      len -= fgLim.suspend;
    }
    const int64_t a = esp_timer_get_time();
    e = slice(chip, addr, size, len, first, &fin, &act, &sus, &odd);
    note(first ? 'E' : 'e', a, size);
    if (!sliceUs) gateExit(); else lastEnd = esp_timer_get_time();
    if (e != ESP_OK) break;
    const uint32_t hold = act; if (hold > r.maxHoldUs) r.maxHoldUs = hold;
    if (sus > r.maxSuspendUs) r.maxSuspendUs = sus;
    if (odd) r.notSuspended++;
    if (!sliceUs && act > len + fgLim.suspend) fgCnt.over = fgCnt.over + 1;
    r.slices++; r.activeUs += act; first = false;
    if (!fin && pauseUs) { if (pauseUs >= 1000) vTaskDelay(pdMS_TO_TICKS(pauseUs / 1000)); else delayMicroseconds(pauseUs); }
  }
  if (info) *info = r;
  return e;
}

esp_err_t fgEraseCapped(esp_flash_t *chip, uint32_t addr, uint32_t sliceUs, uint32_t pauseUs, uint32_t cap, FgErase *info, bool *ended, uint32_t *restUs) {
  bool fin = false, odd; uint32_t act, sus; esp_err_t e = ESP_OK; FgErase r = {}; *restUs = 0;
  for (uint32_t i = 0; i < cap && !fin && e == ESP_OK; i++) { e = slice(chip, addr, 4096, sliceUs, i == 0, &fin, &act, &sus, &odd); r.slices++; r.activeUs += act; if (act > r.maxHoldUs) r.maxHoldUs = act; if (sus > r.maxSuspendUs) r.maxSuspendUs = sus; if (!fin) delayMicroseconds(pauseUs); if (i % 64 == 63) vTaskDelay(1); }
  *ended = fin; if (!fin && e == ESP_OK) { e = slice(chip, addr, 4096, 400000, false, &fin, &act, &sus, &odd); *restUs = act; if (!fin) e = ESP_FAIL; }
  *info = r; return e;
}
esp_err_t fgEraseFinish(esp_flash_t *chip) { bool fin, odd; uint32_t act, sus; return slice(chip, 0, 4096, 400000, false, &fin, &act, &sus, &odd); }
esp_err_t fgEraseLeave(esp_flash_t *chip, uint32_t addr, uint32_t sliceUs, uint32_t n, bool *finished, uint32_t size) {
  bool odd; uint32_t act, sus; esp_err_t e = ESP_OK; *finished = false;
  for (uint32_t i = 0; i < n && !*finished && e == ESP_OK; i++) { e = slice(chip, addr, size, sliceUs, i == 0, finished, &act, &sus, &odd); delayMicroseconds(200); }
  return e;
}

/* ---------- link-time wrappers ---------- */
extern "C" {
esp_err_t __real_esp_flash_read(esp_flash_t *, void *, uint32_t, uint32_t);
esp_err_t __real_esp_flash_write(esp_flash_t *, const void *, uint32_t, uint32_t);
esp_err_t __real_esp_flash_erase_region(esp_flash_t *, uint32_t, uint32_t);

static bool direct(esp_flash_t *chip) { return !running || fgMode == FG_NATIVE || !lockM || xTaskGetSchedulerState() != taskSCHEDULER_RUNNING || (chip && chip != esp_flash_default_chip); }

esp_err_t __wrap_esp_flash_read(esp_flash_t *chip, void *buf, uint32_t addr, uint32_t len) {
  if (direct(chip)) { const int64_t a = esp_timer_get_time(); esp_err_t e = __real_esp_flash_read(chip, buf, addr, len); if (running) { note('R', a, len); fgCnt.reads = fgCnt.reads + 1; } return e; }
  xSemaphoreTakeRecursive(lockM, portMAX_DELAY);
  esp_err_t e = ESP_OK; uint8_t *p = (uint8_t *)buf;
  while (len && e == ESP_OK) {
    const uint32_t full = len > 4096 ? 4096 : len, one = full > 256 ? 256 : full;
    const uint32_t need = fgLim.readBase + (one * fgLim.readPerKB + 1023) / 1024, want = fgLim.readBase + (full * fgLim.readPerKB + 1023) / 1024;
    const uint32_t s = gateEnter(need, want);
    if (!s) { e = ESP_ERR_TIMEOUT; break; }
    uint32_t n = s >= want ? full : ((s - fgLim.readBase) * 1024 / fgLim.readPerKB) & ~3u; if (n > full) n = full; if (n < 4) n = one;
    const int64_t a = esp_timer_get_time();
    e = __real_esp_flash_read(chip, p, addr, n); note('R', a, n); gateExit();
    p += n; addr += n; len -= n; fgCnt.reads = fgCnt.reads + 1;
  }
  xSemaphoreGiveRecursive(lockM);
  return e;
}

esp_err_t __wrap_esp_flash_write(esp_flash_t *chip, const void *buf, uint32_t addr, uint32_t len) {
  if (direct(chip)) { const int64_t a = esp_timer_get_time(); esp_err_t e = __real_esp_flash_write(chip, buf, addr, len); if (running) { note('W', a, len); fgCnt.writes = fgCnt.writes + 1; fgCnt.bytes = fgCnt.bytes + len; } return e; }
  xSemaphoreTakeRecursive(lockM, portMAX_DELAY);
  esp_err_t e = ESP_OK; const uint8_t *p = (const uint8_t *)buf;
  while (len && e == ESP_OK) {
    uint32_t full = 4096 - (addr & 255); if (full > len) full = len;     // at most 16 pages, cut at page borders
    const uint32_t pages = ((addr & 255) + full + 255) >> 8;
    const bool idle = fgMode == FG_IDLE;                                 // the plain idle method does not cut operations
    const uint32_t s = gateEnter(idle ? 0 : fgLim.writeBase + fgLim.writePerPage, fgLim.writeBase + pages * fgLim.writePerPage);
    if (!s) { e = ESP_ERR_TIMEOUT; break; }
    uint32_t k = (s - fgLim.writeBase) / fgLim.writePerPage; if (k > pages) k = pages; if (k < 1) k = 1;
    uint32_t n = k * 256 - (addr & 255); if (n > full) n = full;
    if (idle) n = len > 4096 ? 4096 : len;
    const int64_t a = esp_timer_get_time();
    e = __real_esp_flash_write(chip, p, addr, n); note('W', a, n); const int64_t z = esp_timer_get_time(); gateExit();
    if (!idle && z - a > s + fgLim.startDelay) fgCnt.over = fgCnt.over + 1;
    p += n; addr += n; len -= n; fgCnt.writes = fgCnt.writes + 1; fgCnt.bytes = fgCnt.bytes + n;
  }
  xSemaphoreGiveRecursive(lockM);
  return e;
}

esp_err_t __wrap_esp_flash_erase_region(esp_flash_t *chip, uint32_t addr, uint32_t len) {
  if (direct(chip)) { const int64_t a = esp_timer_get_time(); esp_err_t e = __real_esp_flash_erase_region(chip, addr, len); if (running) { note('E', a, len); fgCnt.erases = fgCnt.erases + 1; } return e; }
  xSemaphoreTakeRecursive(lockM, portMAX_DELAY);
  esp_err_t e = ESP_OK;
  if (fgMode == FG_IDLE) {                                               // whole request, block erases included, one unit at a time
    while (len && e == ESP_OK) {
      const uint32_t n = (len >= 65536 && !(addr & 65535)) ? 65536 : 4096;
      if (!gateEnter(0, 1)) { e = ESP_ERR_TIMEOUT; break; }
      const int64_t a = esp_timer_get_time();
      e = __real_esp_flash_erase_region(chip, addr, n); note('E', a, n); gateExit();
      addr += n; len -= n; fgCnt.erases = fgCnt.erases + 1;
    }
  } else while (len && e == ESP_OK) {
    const uint32_t n = (len >= 65536 && !(addr & 65535) && !fgLim.sectorOnly && fgMode != FG_WHOLE) ? 65536 : 4096;
    FgErase r = {}; e = fgEraseUnit(esp_flash_default_chip, addr, n, 0, 0, &r);
    fgCnt.erases = fgCnt.erases + 1; fgCnt.slices = fgCnt.slices + r.slices; fgCnt.eraseActive = fgCnt.eraseActive + r.activeUs;
    addr += n; len -= n;
  }
  if (e != ESP_OK && e != ESP_ERR_TIMEOUT) fgCnt.errors = fgCnt.errors + 1;
  xSemaphoreGiveRecursive(lockM);
  return e;
}
}
