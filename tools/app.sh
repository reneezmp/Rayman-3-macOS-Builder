#!/bin/zsh
# Make the Rayman 3.app bundle.  It never touches build/Rayman3-Test or the real
# Application Support folder.
# PK_GAME: installed game folder (default private/game)
# PK_WINDOWS: the optional windows settings folder (default private/windows)
# PK_BUILD: where rayman3 and the icons were made (default build)
# PK_APP: where the app is written (default <build>/Rayman 3.app)
# PK_CHIPS is passed to tools/build.sh (default: both chips).
set -e -o pipefail
cd ${0:a:h:h}
ROOT=$PWD
GAME=${PK_GAME:-$ROOT/private/game}
GAME=${GAME:A}
WINDOWS=${PK_WINDOWS:-$ROOT/private/windows}
WINDOWS=${WINDOWS:A}
BUILD=${PK_BUILD:-$ROOT/build}
BUILD=${BUILD:A}
export PK_GAME=$GAME PK_BUILD=$BUILD PK_CHIPS=${PK_CHIPS:-arm64 x86_64}
APP=${PK_APP:-$BUILD/Rayman 3.app}
APP=${APP:A}
/bin/zsh tools/build.sh
rm -rf "$APP"
mkdir -p "$APP/Contents/MacOS" "$APP/Contents/Resources"
cp "$BUILD/rayman3" "$APP/Contents/MacOS/rayman3"
cp -cR "$GAME" "$APP/Contents/Resources/game"
if [[ -d "$WINDOWS" ]]; then
  cp -cR "$WINDOWS" "$APP/Contents/Resources/windows"
  rm -f "$APP/Contents/Resources/windows/Ubisoft/ubi.ini"
fi
# An app never ships saves or settings: the owner's own are made on first start.
find "$APP/Contents/Resources/game/GAMEDATA" -maxdepth 1 -name 'SaveGame*' -exec rm -rf {} + 2>/dev/null || true
rm -f "$APP/Contents/Resources/game/controller.ini" "$APP/Contents/Resources/game/display.ini"
# ICON selects the logo version (1, 2 or 3).  A missing icon is fine: macOS then
# uses its plain one.  Do not throw away a finished app because of it.
ICON=1
ICONSEARCH="$BUILD/pictures/icons/$ICON.icns"
if [[ ! -f "$ICONSEARCH" || ! -f "$BUILD/pictures/icons.png" ]]; then
  if [[ -d "$GAME" && -f "$GAME/Rayman3.exe" && -f "$GAME/binkw32.dll" ]]; then
    /bin/zsh tools/icons.sh || echo "The icon could not be made; the app will use the plain macOS icon." >&2
  fi
fi
if [[ -f "$BUILD/pictures/icons/$ICON.icns" ]]; then
  cp "$BUILD/pictures/icons/$ICON.icns" "$APP/Contents/Resources/AppIcon.icns"
fi
cat > "$APP/Contents/Info.plist" <<'PLIST'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
  <key>CFBundleName</key><string>Rayman 3</string>
  <key>CFBundleDisplayName</key><string>Rayman 3</string>
  <key>CFBundleIdentifier</key><string>local.rayman3.port</string>
  <key>CFBundleExecutable</key><string>rayman3</string>
  <key>CFBundlePackageType</key><string>APPL</string>
  <key>CFBundleShortVersionString</key><string>1.0</string>
  <key>CFBundleVersion</key><string>1</string>
  <key>CFBundleIconFile</key><string>AppIcon</string>
  <key>LSMinimumSystemVersion</key><string>11.0</string>
  <key>CFBundleDevelopmentRegion</key><string>en</string>
  <key>CFBundleLocalizations</key><array><string>en</string><string>fr</string><string>pt-BR</string></array>
  <key>NSHighResolutionCapable</key><true/>
  <key>LSApplicationCategoryType</key><string>public.app-category.games</string>
  <key>GCSupportsControllerUserInteraction</key><true/>
  <key>NSBluetoothAlwaysUsageDescription</key><string>Rayman 3 uses your controller to play.</string>
  <key>NSBluetoothPeripheralUsageDescription</key><string>Rayman 3 uses your controller to play.</string>
  <key>NSPrincipalClass</key><string>NSApplication</string>
</dict>
</plist>
PLIST
codesign --force --deep -s - "$APP"
du -sh "$APP"
echo "Owner's folder: $HOME/Library/Application Support/Rayman 3"
