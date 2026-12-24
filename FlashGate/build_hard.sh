#!/bin/bash
# build_hard.sh <suffix>: the image for the test with the reset line
cd "$(dirname "$0")"
W="-Wl,--wrap=esp_flash_read -Wl,--wrap=esp_flash_write -Wl,--wrap=esp_flash_erase_region"
for b in s3 esp32; do F="esp32:esp32:esp32"; [ $b = s3 ] && F="esp32:esp32:esp32s3:FlashSize=16M"
arduino-cli compile -b $F --warnings none --build-property "compiler.c.elf.extra_flags=$W" --build-property "compiler.cpp.extra_flags=-DHARD $2" --build-path $WORK/build_hard_$b . 2>&1 | grep -i "error\|Sketch uses" | cut -c1-200
D=$WORK/images/${b}_$1; mkdir -p $D; B=$WORK/build_hard_$b
cp $B/FlashGate.ino.bootloader.bin $D/bootloader.bin; cp $B/FlashGate.ino.partitions.bin $D/partitions.bin; cp $B/boot_app0.bin $D/boot_app0.bin; cp $B/FlashGate.ino.bin $D/app.bin; cp $WORK/images/${b}_g22/parts.json $D/parts.json; done
