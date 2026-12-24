#!/bin/bash
# build_xip.sh <suffix>: ESP32-S3 with code and constants copied to external RAM at the start (the SDK options SPIRAM_FETCH_INSTRUCTIONS and SPIRAM_RODATA)
set -e
cd "$(dirname "$0")"
W="-Wl,--wrap=esp_flash_read -Wl,--wrap=esp_flash_write -Wl,--wrap=esp_flash_erase_region"
arduino-cli compile -b "esp32:esp32:esp32s3:FlashSize=16M,PSRAM=opi" --warnings none --build-property "compiler.sdk.path=$WORK/xip/sdk" --build-property "compiler.c.elf.extra_flags=$W" --build-property "compiler.cpp.extra_flags=-DXIPRAM" --build-path $WORK/build_xip . 2>&1 | grep -i "error\|undefined\|multiple\|Sketch uses" | cut -c1-300
D=$WORK/images/s3_$1; mkdir -p $D; B=$WORK/build_xip
cp $B/FlashGate.ino.bootloader.bin $D/bootloader.bin; cp $B/FlashGate.ino.partitions.bin $D/partitions.bin; cp $WORK/build_s3/boot_app0.bin $D/boot_app0.bin; cp $B/FlashGate.ino.bin $D/app.bin
