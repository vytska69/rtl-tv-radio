#!/bin/bash
# Download libusb sources (compiled into the app with the NDK) into android/deps.
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p deps && cd deps
gh release download -R libusb/libusb v1.0.30 -p "libusb-1.0.30.tar.bz2" --clobber
tar xjf libusb-1.0.30.tar.bz2
echo "deps ready"
