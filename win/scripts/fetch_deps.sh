#!/bin/bash
# Download the Windows build dependencies (FFmpeg LGPL shared, libusb, USB driver installers) into win/deps.
# fetch_deps.sh [x64|arm64]
set -euo pipefail
ARCH=${1:-x64}
FFARCH=win64; [ "$ARCH" = arm64 ] && FFARCH=winarm64
cd "$(dirname "$0")/.."
mkdir -p deps && cd deps
gh release download -R BtbN/FFmpeg-Builds latest -p "ffmpeg-n9.1-latest-$FFARCH-lgpl-shared-9.1.zip" --clobber
gh release download -R libusb/libusb v1.0.30 -p "libusb-1.0.30.7z" --clobber
# the ready-made ARM64 libusb needs the Visual C++ runtime, which a new computer lacks: build_core.sh builds it from source
if [ "$ARCH" = arm64 ]; then
  gh release download -R libusb/libusb v1.0.30 -p "libusb-1.0.30.tar.bz2" --clobber
  tar xjf libusb-1.0.30.tar.bz2
fi
# UsbDk exists for x64 only
[ "$ARCH" = arm64 ] || gh release download -R daynix/UsbDk v1.00-22 -p "UsbDk_1.0.22_x64.msi" --clobber
mkdir -p ffmpeg libusb
7zz x -y -offmpeg ffmpeg-n9.1-latest-$FFARCH-lgpl-shared-9.1.zip >/dev/null
7zz x -y -olibusb libusb-1.0.30.7z >/dev/null
# wdi-simple.exe (silent WinUSB installer, libwdi LGPL) built by the "Build wdi-simple" GitHub workflow of this repository
# (wdi-simple-arm64 also carries the ARM64 part that installs a driver on Windows on ARM)
if [ "$ARCH" = arm64 ]; then WDI=wdi-simple-arm64; else WDI=wdi-simple; fi
[ -f $WDI.exe ] && { echo "deps ready"; exit 0; }
RID=$(gh run list -R vytska69/rtl-tv-radio --workflow libwdi.yml --status success --limit 1 --json databaseId --jq '.[0].databaseId')
rm -rf wdi
gh run download "$RID" -R vytska69/rtl-tv-radio -n $WDI -D wdi
cp "$(find wdi -name wdi-simple.exe | head -1)" $WDI.exe
echo "deps ready"
