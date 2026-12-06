#!/bin/bash
# Packages a built gyar into gyar.app, signed ad hoc.
# Usage: packaging/macos/make_app.sh [build_dir]   (default: build). Writes <build_dir>/gyar.app.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
BUILD="$(cd "${1:-$ROOT/build}" && pwd)"
APP="$BUILD/gyar.app"
VERSION="$(sed -n 's/.*kGyarVersion = "v\{0,1\}\([^"]*\)".*/\1/p' "$ROOT/src/aim/core/version.h")"
[ -x "$BUILD/bin/gyar" ] || { echo "No $BUILD/bin/gyar; build the gyar target first." >&2; exit 1; }

rm -rf "$APP"
mkdir -p "$APP/Contents/MacOS" "$APP/Contents/Resources/shaders/compiled"
cp "$BUILD/bin/gyar" "$APP/Contents/MacOS/gyar"
# Symbol names are only for debugging: $BUILD/bin/gyar keeps them (same UUID, for atos). The app
# keeps only the symbols it imports.
strip "$APP/Contents/MacOS/gyar"
cp -R "$BUILD/bin/resources" "$APP/Contents/Resources/resources"
# Metal only loads the .msl shaders (the .spv and .dxil ones are for Vulkan and Direct3D).
cp "$BUILD/bin/shaders/compiled/"*.msl "$APP/Contents/Resources/shaders/compiled/"
cp "$ROOT/packaging/macos/gyar.icns" "$APP/Contents/Resources/gyar.icns"
sed "s/@VERSION@/$VERSION/g" "$ROOT/packaging/macos/Info.plist.in" > "$APP/Contents/Info.plist"
codesign --force -s - "$APP"
codesign --verify "$APP"
echo "$APP (version $VERSION)"
