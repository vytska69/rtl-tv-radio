#!/bin/bash
# Build RTL Radio and package a self-contained .app (zip + dmg) into ../dist
set -euo pipefail
cd "$(dirname "$0")/.."
xcodegen generate >/dev/null
xcodebuild -project RTLRadio.xcodeproj -scheme RTLRadio -configuration Release -derivedDataPath build/dd build | grep -E "error:|BUILD" || true
APP="build/dd/Build/Products/Release/RTL Radio.app"
[ -d "$APP" ] || { echo "build failed"; exit 1; }
DIST=../dist
mkdir -p "$DIST"
rm -rf "$DIST/RTL Radio.app"
cp -R "$APP" "$DIST/"
python3 -I ../app/scripts/bundle_dylibs.py "$DIST/RTL Radio.app"
codesign --force --deep --sign - "$DIST/RTL Radio.app"
codesign --verify --deep "$DIST/RTL Radio.app" && echo "signature ok"
VER=$(/usr/libexec/PlistBuddy -c "Print CFBundleShortVersionString" "$DIST/RTL Radio.app/Contents/Info.plist")
(cd "$DIST" && rm -f "RTL-Radio-$VER-macOS-arm64.zip" && ditto -c -k --sequesterRsrc --keepParent "RTL Radio.app" "RTL-Radio-$VER-macOS-arm64.zip")
STAGE=$(mktemp -d)
cp -R "$DIST/RTL Radio.app" "$STAGE/"
ln -s /Applications "$STAGE/Applications"
hdiutil create -quiet -volname "RTL Radio" -srcfolder "$STAGE" -ov -format UDZO "$DIST/RTL-Radio-$VER-macOS-arm64.dmg"
rm -rf "$STAGE"
ls -la "$DIST"/RTL-Radio-*
