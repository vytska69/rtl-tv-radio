#!/bin/bash
# Build an UNSIGNED .ipa of the iPhone app (sign it yourself, e.g. with AltStore / SideStore).
set -euo pipefail
cd "$(dirname "$0")/.."
xcodegen -q
xcodebuild -project RTLTVRemote.xcodeproj -scheme RTLTVRemote -configuration Release -sdk iphoneos \
  -derivedDataPath build CODE_SIGNING_ALLOWED=NO CODE_SIGNING_REQUIRED=NO CODE_SIGN_IDENTITY="" build | grep -E "error:|BUILD" || true
APP=build/Build/Products/Release-iphoneos/"RTL TV.app"
[ -d "$APP" ] || { echo "build failed"; exit 1; }
rm -rf build/ipa && mkdir -p build/ipa/Payload && cp -R "$APP" build/ipa/Payload/
mkdir -p ../dist && (cd build/ipa && rm -f ../../../dist/RTL-TV-1.0-iOS-unsigned.ipa && zip -qr ../../../dist/RTL-TV-1.0-iOS-unsigned.ipa Payload)
ls -la ../dist/RTL-TV-1.0-iOS-unsigned.ipa
