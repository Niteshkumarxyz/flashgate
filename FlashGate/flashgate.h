// FlashGate: decides when a flash operation may stop the other core.
// Works below the partition API: esp_flash_read, esp_flash_write and esp_flash_erase_region are wrapped at link time.
#pragma once
#include <Arduino.h>
#include "esp_flash.h"

#define FG_MAX_TASKS 6
enum FgMode : uint8_t { FG_NATIVE, FG_IDLE, FG_WHOLE, FG_SLICED, FG_FIXED, FG_GAP, FG_SERVER, FG_TOL };   // TOL: sliced, only while no job is open, pieces up to the blocking tolerance of the task set, which is known before the start; FIXED: pieces of about 1 ms at any time, then a pause; GAP: sliced, but only between the end of all jobs and the next release; SERVER: sliced, pieces of one length at a fixed distance, both chosen before the start
struct FgTask { uint32_t T, D, C; int32_t O; uint8_t c0, sp; };   // c0: 1 when the task runs on core 0, the core of the flash work; sp: 1 for a sporadic task, whose jobs arrive at any time but at least T apart
//     // period, deadline, bound of the execution time, offset of the first release, all in us; index 0 has the highest priority

struct FgLimits {                                  // measured on the chip in use, us
  uint32_t startDelay  = 1800;                     // call to stall, when another operation ended less than 3 ms ago
  uint32_t startIdle   = 120;                      // call to stall otherwise
  uint32_t readBase = 40, readPerKB = 100;
  uint32_t writeBase = 60, writePerPage = 360;
  uint32_t eraseMax = 36000;                       // longest 4 KB erase that has to be expected
  uint32_t suspend = 150;                          // suspend command until the chip can be read again, with overhead
  uint32_t sliceMin = 1000;                        // shortest useful erase slice
  uint32_t fixedUs = 1000;                         // piece length of the mode FIXED
  uint32_t early = 600;                            // after a stall the system tick can release a job this much too early
  uint32_t sectorOnly = 0;                         // 1: carries out 64 KB erases sector by sector
  uint32_t noKick = 0;                             // 1: core 1 is not told to look for new jobs after a stall (test only)
};
struct FgCount {
  uint32_t reads, writes, erases, slices, forced, refused, errors, over;
  uint32_t maxHold, maxWait, maxDecide; uint64_t sumWait, bytes, eraseActive, sumHold; uint32_t pieces;
};
extern FgLimits fgLim;
extern volatile FgCount fgCnt;
extern volatile FgMode fgMode;

void fgInit();
bool fgServer(uint32_t eraseUs, uint32_t *len, uint32_t *dist);   // chooses length and distance of the pieces for the mode SERVER by a response time test
int32_t fgTolerance();                             // longest block that every task can bear when all jobs are released right after its start, us; for the mode TOL
void fgTasks(const FgTask *t, int n);              // declare the periodic tasks of core 1
void fgOffset(int i, int32_t O);                   // first release of task i, relative to the common start
void fgStart(int64_t t0);                          // common release time of job 0 of all tasks
void fgStop();
void fgResetCounters();
void fgRelease(int i);                             // a job of the sporadic task i has arrived; called by the interrupt handler or task that releases it
void fgJobDone(int i);                             // called by task i after each job
void fgJobsDoneISR(int i, uint32_t n);             // the same for an interrupt handler: n jobs have ended since the start
void fgCost(uint32_t *slackCyc, uint32_t *doneCyc, uint32_t *gateCyc);   // measures the run time of the gate in processor cycles
int32_t fgSlack(int64_t now);                      // longest stall that core 1 can take from now on, us
uint32_t fgDone(int i);

// One 4 KB erase in slices. sliceUs = 0: slice length follows the slack. Returns ESP_OK when the sector is blank.
struct FgErase { uint32_t slices, activeUs, maxHoldUs, maxSuspendUs, notSuspended; };
esp_err_t fgEraseUnit(esp_flash_t *chip, uint32_t addr, uint32_t size, uint32_t sliceUs, uint32_t pauseUs, FgErase *info);   // size: 4096 or 65536
esp_err_t fgEraseSector(esp_flash_t *chip, uint32_t addr, uint32_t sliceUs, uint32_t pauseUs, FgErase *info);
// Test only: starts an erase, runs up to n slices and returns while the erase is still suspended. *finished tells whether it had ended.
// Test only: at most cap slices of sliceUs, then the rest of the erase in one piece. *ended: the slices were enough. *restUs: time of the last piece.
esp_err_t fgEraseCapped(esp_flash_t *chip, uint32_t addr, uint32_t sliceUs, uint32_t pauseUs, uint32_t cap, FgErase *info, bool *ended, uint32_t *restUs);
esp_err_t fgEraseFinish(esp_flash_t *chip);         // resumes a suspended erase and waits for its end with the caches off
esp_err_t fgEraseLeave(esp_flash_t *chip, uint32_t addr, uint32_t sliceUs, uint32_t n, bool *finished, uint32_t size = 4096);
int64_t fgStall(uint32_t us, bool kick);              // test only: stops both cores like a flash operation, without one. Returns the time of its end
esp_err_t fgCommand(esp_flash_t *chip, uint8_t cmd, uint32_t addr, uint8_t addrBits, uint8_t dummyBits, uint8_t *in, uint8_t inLen);

// optional log of single operations
struct FgOp { int32_t t; uint32_t dur; uint32_t len; char kind; int32_t dec; uint32_t got; };
extern FgOp *fgLog; extern uint32_t fgLogMax; extern volatile uint32_t fgLogN; extern int64_t fgLogZero; extern volatile bool fgLogRing, fgLogFrozen;   // ring: keeps the newest entries until it is frozen
