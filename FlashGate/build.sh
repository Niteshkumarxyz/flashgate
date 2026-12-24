#!/bin/bash
# usage: build.sh s3|esp32
set -e
cd "$(dirname "$0")"
W="-Wl,--wrap=esp_flash_read -Wl,--wrap=esp_flash_write -Wl,--wrap=esp_flash_erase_region"
if [ $1 = s3 ]; then F="esp32:esp32:esp32s3:FlashSize=16M"; B=0x0; else F="esp32:esp32:esp32"; B=0x1000; fi
arduino-cli compile -b $F --warnings default --build-property "compiler.c.elf.extra_flags=$W" --build-path $WORK/build_$1 . 2>&1 | tail -${2:-25}
