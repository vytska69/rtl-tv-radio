#!/bin/bash
# Cross-compile rtltvcore.dll (DVB-T engine + player + librtlsdr) for Windows.
# build_core.sh [x64|arm64]: x64 needs mingw-w64, arm64 needs llvm-mingw (https://github.com/mstorsjo/llvm-mingw) in PATH.
set -euo pipefail
cd "$(dirname "$0")/.."
DEPS=deps
ARCH=${1:-x64}
case $ARCH in
  x64) TOOL=x86_64-w64-mingw32; FFARCH=win64; USBDIR=VS2022/MS64/dll ;;
  arm64) TOOL=aarch64-w64-mingw32; FFARCH=winarm64; USBDIR=VS2025/ARM64/dll ;;
  *) echo "unknown architecture: $ARCH" >&2; exit 2 ;;
esac
FF=$(ls -d $DEPS/ffmpeg/ffmpeg-*-$FFARCH-* | head -1)
USB=$DEPS/libusb
OUT=build/native-$ARCH
rm -rf $OUT
mkdir -p $OUT
V=../vendor/rtlsdr
C=../app/Core
$TOOL-gcc -O2 -shared -o $OUT/rtltvcore.dll \
  -I$V -I$FF/include -I$USB/include -Drtlsdr_STATIC -D_WIN32_WINNT=0x0601 -Wall -Wno-unused-function -Wno-sign-compare \
  $C/dvbcore.c $C/player.c $C/devreport.c $V/librtlsdr.c $V/tuner_e4k.c $V/tuner_fc0012.c $V/tuner_fc0013.c $V/tuner_fc2580.c $V/tuner_r82xx.c \
  -L$FF/lib -lavformat -lavcodec -lavfilter -lswscale -lswresample -lavutil $USB/$USBDIR/libusb-1.0.dll \
  -lwinmm -lgdi32 -luser32 \
  -static-libgcc -Wl,-Bstatic -lpthread -Wl,-Bdynamic \
  -Wl,--out-implib,$OUT/librtltvcore.dll.a
for l in avcodec avformat avfilter avutil swscale swresample; do cp $FF/bin/$l-*.dll $OUT/; done
cp $USB/$USBDIR/libusb-1.0.dll $OUT/
ls -la $OUT
$TOOL-objdump -p $OUT/rtltvcore.dll | grep "DLL Name" | sort -u
