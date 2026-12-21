#!/bin/bash
# Build the Windows version on macOS/Linux: native DLL (mingw-w64) + WPF app (dotnet), then zip.
set -euo pipefail
cd "$(dirname "$0")/.."
./scripts/build_core.sh >/dev/null
VER=$(grep -oE "<Version>[^<]+" RTLTV/RTLTV.csproj | head -1 | sed "s/<Version>//; s/\.0$//")
export DOTNET_CLI_TELEMETRY_OPTOUT=1 DOTNET_NOLOGO=1
[ -d /opt/homebrew/opt/dotnet/libexec ] && export DOTNET_ROOT=/opt/homebrew/opt/dotnet/libexec
rm -rf publish
dotnet publish RTLTV/RTLTV.csproj -c Release -o publish/RTL-TV | grep -E "error|->" || true
cp README-Windows.txt publish/RTL-TV/
rm -f publish/RTL-TV/createdump.exe
mkdir -p ../dist
rm -f ../dist/RTL-TV-$VER-windows-x64.zip
(cd publish && 7zz a -tzip -mx=9 ../../dist/RTL-TV-$VER-windows-x64.zip RTL-TV >/dev/null)
ls -la ../dist/RTL-TV-$VER-windows-x64.zip

# Portable single-file exe
rm -rf publish/portable
dotnet publish RTLTV/RTLTV.csproj -c Release -o publish/portable -p:PublishSingleFile=true \
  -p:IncludeAllContentForSelfExtract=true -p:EnableCompressionInSingleFile=true -p:DebugType=none | grep -E "error" || true
cp publish/portable/RTLTV.exe ../dist/RTL-TV-$VER-portable.exe
# Installer
makensis -V2 -DVERSION=$VER installer.nsi
ls -la ../dist/*.exe
