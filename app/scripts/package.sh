#!/bin/bash
# Build RTL TV and package a self-contained .app (zip + dmg) into ../dist
set -euo pipefail
cd "$(dirname "$0")/.."
xcodegen generate >/dev/null
xcodebuild -project RTLTV.xcodeproj -scheme RTLTV -configuration Release -derivedDataPath build/dd build | grep -E "error:|BUILD" || true
APP="build/dd/Build/Products/Release/RTL TV.app"
[ -d "$APP" ] || { echo "build failed"; exit 1; }
DIST=../dist
mkdir -p "$DIST" && rm -rf "$DIST/RTL TV.app"
cp -R "$APP" "$DIST/"
python3 -I scripts/bundle_dylibs.py "$DIST/RTL TV.app"
codesign --force --deep --sign - "$DIST/RTL TV.app"
codesign --verify --deep "$DIST/RTL TV.app" && echo "signature ok"
VER=$(/usr/libexec/PlistBuddy -c "Print CFBundleShortVersionString" "$DIST/RTL TV.app/Contents/Info.plist")
(cd "$DIST" && ditto -c -k --sequesterRsrc --keepParent "RTL TV.app" "RTL-TV-$VER-macOS-arm64.zip")
STAGE=$(mktemp -d)
cp -R "$DIST/RTL TV.app" "$STAGE/"
ln -s /Applications "$STAGE/Applications"
hdiutil create -quiet -volname "RTL TV" -srcfolder "$STAGE" -ov -format UDZO "$DIST/RTL-TV-$VER-macOS-arm64.dmg"
rm -rf "$STAGE"
ls -la "$DIST"
