#!/bin/bash
# Build the signed release APK. Needs JDK 17, Android SDK (API 36, NDK 28, CMake 3.22.1) and
# android/keystore.properties pointing to your own signing key (see README).
set -euo pipefail
cd "$(dirname "$0")/.."
[ -d deps/libusb-1.0.30 ] || ./scripts/fetch_deps.sh
export JAVA_HOME="${JAVA_HOME:-/opt/homebrew/opt/openjdk@17/libexec/openjdk.jdk/Contents/Home}"
export ANDROID_HOME="${ANDROID_HOME:-/opt/homebrew/share/android-commandlinetools}"
[ -f local.properties ] || echo "sdk.dir=$ANDROID_HOME" > local.properties
gradle --no-daemon assembleRelease
mkdir -p ../dist && cp app/build/outputs/apk/release/app-release.apk ../dist/RTL-TV-1.1.1-android.apk
cp radio/build/outputs/apk/release/radio-release.apk ../dist/RTL-Radio-1.0-android.apk
ls -la ../dist/RTL-TV-1.1.1-android.apk ../dist/RTL-Radio-1.0-android.apk
