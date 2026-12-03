#!/bin/bash
# Download the Windows build dependencies (FFmpeg LGPL shared, libusb, UsbDk driver) into win/deps.
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p deps && cd deps
gh release download -R BtbN/FFmpeg-Builds latest -p "ffmpeg-n9.1-latest-win64-lgpl-shared-9.1.zip" --clobber
gh release download -R libusb/libusb v1.0.30 -p "libusb-1.0.30.7z" --clobber
gh release download -R daynix/UsbDk v1.00-22 -p "UsbDk_1.0.22_x64.msi" --clobber
mkdir -p ffmpeg libusb
7zz x -y -offmpeg ffmpeg-n9.1-latest-win64-lgpl-shared-9.1.zip >/dev/null
7zz x -y -olibusb libusb-1.0.30.7z >/dev/null
# wdi-simple.exe (silent WinUSB installer, libwdi LGPL) built by the "Build wdi-simple" GitHub workflow of this repository
RID=$(gh run list -R vytska69/rtl-tv-radio --workflow libwdi.yml --status success --limit 1 --json databaseId --jq '.[0].databaseId')
rm -rf wdi && gh run download "$RID" -R vytska69/rtl-tv-radio -n wdi-simple -D wdi && cp wdi/examples/wdi-simple.exe .
echo "deps ready"
