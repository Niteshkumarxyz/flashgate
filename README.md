# FlashGate

Flash writes and erases on dual-core ESP32 chips that do not make real-time tasks late.

On the ESP32 and the ESP32-S3, a write or an erase of the external flash chip stops both cores. An erase of one 4 KB sector takes about 25 ms. FlashGate is a small layer below the flash interface of the ESP-IDF. It cuts reads, writes and erases into pieces and starts a piece only if a slack test shows that all declared tasks can still meet their deadlines. The settings library (NVS), the LittleFS file system and the update library run on top of it without changes.

This repository holds the firmware, the raw logs of all measurements, a simulator, an exhaustive check of the theory for small task sets, and the evaluation.

Author: Nitesh Kumar

## Contents

| Folder | What it holds |
|---|---|
| `FlashGate/` | Firmware. `flashgate.cpp` and `flashgate.h` are the gate itself. `FlashGate.ino`, `work.h` and `net.*` are the test program. `cnn_model.h` and `mlp_model.h` hold the two networks. |
| `external_ram/` | Script that compiles the six source files of the SDK that depend on the option "run code and constants from external RAM". |
| `host/` | Program that uploaded the firmware, sent the commands, saved the logs and pulled the reset line in the reset tests. |
| `training/` | Training of the convolutional network and its conversion to 8-bit integers. |
| `simulation/` | Simulator (`sim4.c`), the script with all calls (`run_all.py`) and the results. |
| `exhaustive_check/` | Program that visits all states of small task sets (`check.c`), the parameter lists and the results. |
| `results/` | Raw logs of the two boards. `results/README.md` explains the files and the lines. |
| `analysis/` | `paper_numbers.py` recomputes the numbers from the logs, `evidence.csv` lists each number with its log files, `figures.py` draws the figures. |

## Check the numbers

Python 3 with numpy and matplotlib is enough.

```
python3 analysis/paper_numbers.py     # writes analysis/evidence.csv and prints every difference
python3 analysis/figures.py           # writes the figures to analysis/figures
```

The simulation needs gcc and takes some minutes on three processor cores. All random numbers have fixed seeds.

```
python3 simulation/run_all.py new_results 3
```

The exhaustive check reads one line of a parameter list per call.

```
cd exhaustive_check && gcc -O3 check.c -o check && while read p; do ./check $p; done < list.txt
```

`list_mut.txt` holds the runs in which one part of the test was removed on purpose, so that the check has to find violations. The list with four tasks covers half of the sets.

## Build the firmware

The firmware was built with `arduino-cli`, the Arduino core 3.3.11 for ESP32 (ESP-IDF 5.5.5) and the library versions that come with it.

```
export WORK=/path/to/a/build/folder
cd FlashGate && ./build.sh s3          # or: ./build.sh esp32
```

`build.sh` sets the linker options that wrap the three flash functions of the SDK. `build_hard.sh` builds the version for the reset tests, and `build_xip.sh` the one that runs from external RAM. For hardware suspend, the three SDK files `esp_flash_spi_init.c`, `spi_flash_chip_boya.c` and `spi_flash_os_func_app.c` were compiled again with the option `SPI_FLASH_AUTO_SUSPEND`, and the flag `SPI_FLASH_CHIP_CAP_SUSPEND` was added to the capabilities in `spi_flash_chip_boya.c`, because the driver does not accept this chip.

**Warning:** the test program overwrites the second program slot, the settings and the file system of the board, and the wear tests use up erase cycles.

After a reset, the board prints `READY` at 115200 baud and waits for a command such as `mapp 10 3`. The `RUN` line of each log shows the command that produced it.

## Use the gate in a program

```cpp
#include "flashgate.h"
FgTask t[] = {{5000, 5000, 72, 0, 0, 0}, {20000, 20000, 766, 0, 0, 0}};   // period, deadline, execution-time bound in µs; highest priority first
fgInit(); fgTasks(t, 2); fgMode = FG_SLICED; fgStart(t0);                  // t0: common release time of the first jobs
// at the end of each job of task i:   fgJobDone(i);
// when an event releases a sporadic job: fgRelease(i);
```

The limits in `fgLim` belong to the flash chip and the drivers in use and have to be measured. The execution-time bounds must hold, and with tasks on both cores they must include the influence of the other core.

## Licences

The code is under the MIT licence (`LICENSE`). The logs, the results of the simulation and the tables are under CC BY 4.0 (`LICENSE-DATA.md`). The test images inside `mlp_model.h` come from the UCI data set Optical Recognition of Handwritten Digits (E. Alpaydin and C. Kaynak, CC BY 4.0) and those inside `cnn_model.h` from MNIST (Y. LeCun and C. Cortes, CC BY-SA 3.0), taken from scikit-learn and mlxtend.

An AI tool was used in all stages of this work, also for the code and the evaluation. The author reviewed the content and is responsible for it.
