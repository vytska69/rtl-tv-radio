#!/bin/bash
# Build UNSIGNED .ipa files of the iPhone apps (sign them yourself, e.g. with AltStore / SideStore).
set -euo pipefail
cd "$(dirname "$0")/.."
xcodegen -q
build() {   # scheme, product name, ipa name prefix (e.g. RTL-TV)
  xcodebuild -project RTLTVRemote.xcodeproj -scheme "$1" -configuration Release -sdk iphoneos \
    -derivedDataPath build CODE_SIGNING_ALLOWED=NO CODE_SIGNING_REQUIRED=NO CODE_SIGN_IDENTITY="" build | grep -E "error:|BUILD" || true
  local APP="build/Build/Products/Release-iphoneos/$2.app"
  [ -d "$APP" ] || { echo "build of $1 failed"; exit 1; }
  local VER
  VER=$(/usr/libexec/PlistBuddy -c "Print CFBundleShortVersionString" "$APP/Info.plist")
  local IPA="$3-$VER-iOS-unsigned.ipa"
  rm -rf build/ipa && mkdir -p build/ipa/Payload && cp -R "$APP" build/ipa/Payload/
  mkdir -p ../dist && (cd build/ipa && rm -f "../../../dist/$IPA" && zip -qr "../../../dist/$IPA" Payload)
  ls -la "../dist/$IPA"
}
build RTLTVRemote "RTL TV" RTL-TV
build RTLRadioRemote "RTL Radio" RTL-Radio
build USBProbe "USB Test" RTL-USB-Test
