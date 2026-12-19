#!/bin/bash
# Build UNSIGNED .ipa files of the iPhone apps (sign them yourself, e.g. with AltStore / SideStore).
set -euo pipefail
cd "$(dirname "$0")/.."
xcodegen -q
build() {   # scheme, product name, ipa name
  xcodebuild -project RTLTVRemote.xcodeproj -scheme "$1" -configuration Release -sdk iphoneos \
    -derivedDataPath build CODE_SIGNING_ALLOWED=NO CODE_SIGNING_REQUIRED=NO CODE_SIGN_IDENTITY="" build | grep -E "error:|BUILD" || true
  local APP="build/Build/Products/Release-iphoneos/$2.app"
  [ -d "$APP" ] || { echo "build of $1 failed"; exit 1; }
  rm -rf build/ipa && mkdir -p build/ipa/Payload && cp -R "$APP" build/ipa/Payload/
  mkdir -p ../dist && (cd build/ipa && rm -f "../../../dist/$3" && zip -qr "../../../dist/$3" Payload)
  ls -la "../dist/$3"
}
build RTLTVRemote "RTL TV" RTL-TV-1.1.1-iOS-unsigned.ipa
build RTLRadioRemote "RTL Radio" RTL-Radio-1.0-iOS-unsigned.ipa
build USBProbe "USB Test" RTL-USB-Test-1.0-iOS-unsigned.ipa
