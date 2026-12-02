#!/bin/bash
# Cross-compile rtltvcore.dll (DVB-T engine + player + librtlsdr) for Windows x64 with mingw-w64.
set -euo pipefail
cd "$(dirname "$0")/.."
DEPS=deps
FF=$(ls -d $DEPS/ffmpeg/ffmpeg-*-win64-* | head -1)
USB=$DEPS/libusb
OUT=build/native
mkdir -p $OUT
V=../vendor/rtlsdr
C=../app/Core
x86_64-w64-mingw32-gcc -O2 -shared -o $OUT/rtltvcore.dll \
  -I$V -I$FF/include -I$USB/include -Drtlsdr_STATIC -D_WIN32_WINNT=0x0601 -Wall -Wno-unused-function -Wno-sign-compare \
  $C/dvbcore.c $C/player.c $C/devreport.c $V/librtlsdr.c $V/tuner_e4k.c $V/tuner_fc0012.c $V/tuner_fc0013.c $V/tuner_fc2580.c $V/tuner_r82xx.c \
  -L$FF/lib -lavformat -lavcodec -lavfilter -lswscale -lswresample -lavutil $USB/VS2022/MS64/dll/libusb-1.0.dll \
  -lwinmm -lgdi32 -luser32 \
  -static-libgcc -Wl,-Bstatic -lpthread -Wl,-Bdynamic \
  -Wl,--out-implib,$OUT/librtltvcore.dll.a
for l in avcodec avformat avfilter avutil swscale swresample; do cp $FF/bin/$l-*.dll $OUT/; done
cp $USB/VS2022/MS64/dll/libusb-1.0.dll $OUT/
ls -la $OUT
x86_64-w64-mingw32-objdump -p $OUT/rtltvcore.dll | grep "DLL Name" | sort -u
