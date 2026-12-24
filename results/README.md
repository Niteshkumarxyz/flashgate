# Raw logs

Each file is what one board printed over its serial port, line by line. Files that begin with `s3_` come from the ESP32-S3 board (Boya flash chip, 16 MB), files that begin with `esp32_` from the ESP32 board (Puya flash chip, 4 MB). The folder names follow the version of the firmware.

| Folder | Firmware | What was measured |
|---|---|---|
| `v30` | 3.0 to 3.7 | single operations, slices, cost of the gate, restarts, second version of the gate |
| `v40` | 3.9 to 4.2 | early starts, third version of the gate |
| `v50` | 4.3 to 4.7 | pendulum, wrong bounds, wear, long runs, interrupts, updates over Wi-Fi, late starts |
| `v60` | 4.7 | tasks on both cores, resets by the reset line |
| `v70` | 4.7 to 5.33 | application set, random sets, sporadic tasks, requests against the bound, external RAM, hardware suspend |

The lines that the boot loader prints at another baud rate were unreadable and have been left out. Everything else is unchanged.

## Which files belong to which part of the paper

`analysis/evidence.csv` gives the files for every single number. In short:

| Part | Files |
|---|---|
| Section 4, earlier versions of the gate | `v30/esp32_app_try.csv`, `v30/*_random_a*.csv`, `v40/*_random_a*.csv`, `v30/*_after*.csv` |
| Table 2 | the lines `C` and `META` of all logs |
| Table 3 | `v30/*_single*.csv` |
| Fig. 1 | `v50/s3_app_r1.csv`, runs 21 and 23 |
| Fig. 2 | `v30/*_slices*.csv`, `v30/*_short.csv`, `v50/*_bslices.csv` |
| Fig. 3 | `v40/*_early.csv`, `v50/s3_late10k.csv` |
| Restarts and resets | `v30/s3_crash.csv`, `v50/esp32_crash.csv`, `v50/*_crashb.csv`, `v60/*_sus4.csv`, `v60/*_sus64.csv`, `v60/*_hard_*.csv` |
| Cost and wear | `v30/*_cost.csv`, `v50/*_wear2.csv` |
| Tables 4 and 5 | `v70/*_main_app1.csv` to `_main_app3.csv`; hardware suspend: `v70/s3_hw_app_new*.csv`, `v70/s3_hw_blk_new.csv` |
| Run of two hours | `v50/*_soak.csv` |
| Table 6, Fig. 4 | `v70/*_main_r1.csv` to `_main_r4.csv`, `v70/*_main_d.csv`; Whole: `v50/*_random_*.csv`; hardware suspend: `v70/s3_hw_rand2.csv` |
| Table 7 | `v70/*_spor.csv`, `v70/*_sporapp.csv`; Tolerance: `v70/*_tol.csv` |
| Fig. 5 | `v70/*_dl2.csv` |
| Fig. 6 | `v50/*_ctrl_r1.csv` to `_ctrl_r3.csv` |
| Wrong bounds | `v50/*_sens_a.csv`, `v50/*_sens_b.csv` |
| Theorem 2, Fig. 7 | the lines `RQ` in `v70/*_main_r*.csv`, `v70/*_main_d.csv`, `v70/*_main_min.csv`, `v70/*_spor.csv` |
| Tasks on both cores | `v60/*_both.csv`, `v60/*_two.csv`, `v70/*_two.csv`; bounds measured with an idle other core: `v60/two_wrong_bounds/` |
| Table 8 | `v50/s3_ota2.csv`, `v50/esp32_ota4.csv`; first series with a start delay of 100 µs: `v50/s3_ota.csv`, `v50/esp32_ota.csv` |
| Hardware suspend | `v70/s3_hw_*.csv`, `v50/s3_hw_*.csv` |
| External RAM | `v70/s3_xr_*.csv`, `v70/s3_psram_chip.csv` |
| Interrupt test | `v50/*_isr_r2.csv`, `v50/*_isr_r3.csv` |

## Files that are not used, or only in part

* `_try` and `_pilot` mark short trials. They are not used, except `v30/esp32_app_try.csv`, which shows the first version of the gate.
* `_INCOMPLETE` marks logs without an `END` line, because the board stopped responding or the run was stopped. `v70/s3_hw_app_new_INCOMPLETE.csv` and `v70/s3_hw_app_new2_INCOMPLETE.csv` are used up to the point where the board stopped, and `v60/two_wrong_bounds/` for the statement about wrong bounds.
* `v50/*_isr_r1.csv`: the time base of the sample timer was wrong in this run, so it is not used.
* `v50/*_ota*.csv`: the column `over_limit` also counts time after the end of a piece in these versions and has no meaning there.
* `v50/s3_nokick*.csv` and `v40/s3_hunt*`: runs that searched for the late start, without the interrupt to core 1.
* `v50/*_random_*.csv`, `v50/*_app_*.csv`, `v50/*_blk_*.csv` and similar files hold an earlier round of the tests of `v70`. They show the same picture. Only the method Whole is taken from them.

## The lines

The first field names the type of a line, and `HEAD` lines in each log name the columns. Times are in µs unless the name says otherwise.

| Line | Meaning |
|---|---|
| `RUN` | command, time since the start, version of the firmware |
| `META` | chip, flash chip, limits given to the gate, free memory, temperature |
| `C`, `C2`, `C3` | execution times measured before the run; `C2`: both cores alone and together |
| `T` | one task in one run: period, deadline, execution time, bound, jobs, missed jobs, response times |
| `S` | the flash side of one run: operations, bytes, errors, pieces that took longer than allowed |
| `RQ` | mark of a request: run, 0 = made or 1 = finished, time, pieces so far, time of all pieces so far |
| `SP` | pieces of a run, their total time, total waiting time |
| `CORES`, `SPOR` | per task: core, or 1 for a sporadic task |
| `Z`, `TOL` | piece length and distance of Server, greatest length of Tolerance |
| `P` | pendulum: run, method, load, mean angle, largest angle (rad), falls, time (s) |
| `J`, `F` | start and end of single jobs; kind, start, duration and size of single flash operations |
| `O` | one update over Wi-Fi: interface, method, round, valid (1), step, time (ms) |
| `B`, `C`, `D`, `R` in the reset tests | lines after a reset, lines before it, the last lines before it, moment of the reset. Inside: `S` and `D` sector started and done, `V` confirmed setting and record, `N` state found after the start |
| `END` | the run is complete |

The methods are called `native`, `idle`, `whole`, `fixed`, `gap`, `server`, `tolerance`, `sliced` (FlashGate), `hwsuspend` and `xipram` (external RAM). The loads are `nvs` (settings), `log`, `upd` (update), `updblk` (block update) and `upd+log+nvs` (mix).
