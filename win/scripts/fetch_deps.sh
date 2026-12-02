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
echo "deps ready"
