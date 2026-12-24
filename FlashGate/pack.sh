#!/bin/bash
# pack.sh <image name suffix>
set -e
for b in s3 esp32; do
  D=$WORK/images/${b}_$1; mkdir -p $D; B=$WORK/build_$b
  cp $B/FlashGate.ino.bootloader.bin $D/bootloader.bin; cp $B/FlashGate.ino.partitions.bin $D/partitions.bin; cp $B/boot_app0.bin $D/boot_app0.bin; cp $B/FlashGate.ino.bin $D/app.bin
  O=0x0; [ $b = esp32 ] && O=0x1000
  echo "{\"board\":\"$b\",\"files\":[[\"$O\",\"bootloader.bin\"],[\"0x8000\",\"partitions.bin\"],[\"0xe000\",\"boot_app0.bin\"],[\"0x10000\",\"app.bin\"]]}" > $D/parts.json
done
ls -l $WORK/images/*
