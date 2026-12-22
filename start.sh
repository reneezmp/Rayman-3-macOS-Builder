#!/bin/zsh
# Starts Rayman 3 macOS Builder: checks the Apple developer tools, compiles builder/window.m if needed, opens the window.
# Never asks for a password, never uses sudo, never downloads anything.
set -u
PATH=/usr/bin:/bin:/usr/sbin:/sbin   # Apple's own tools, not Homebrew's
ROOT=${0:A:h}
WORK=${R3_BUILDER_WORK:-$HOME/Library/Caches/r3-builder}
APP="$WORK/window/Rayman 3 macOS Builder.app"
EXE="$APP/Contents/MacOS/Rayman 3 macOS Builder"
SRC="$ROOT/builder/window.m"

fr=0
if [[ ${R3_BUILDER_LANG:-} == fr ]]; then fr=1
elif [[ ${R3_BUILDER_LANG:-} != en ]]; then
  first=$(defaults read -g AppleLanguages 2>/dev/null | sed -n '2p' | tr -d ' ",()')
  [[ $first == fr* ]] && fr=1
fi
say() { if (( fr )); then print -r -- "$2"; else print -r -- "$1"; fi }

# 1. macOS 11 or later.
ver=$(sw_vers -productVersion 2>/dev/null)
if [[ ${ver%%.*} -lt 11 ]]; then
  say "Rayman 3 macOS Builder needs macOS 11 or later. This Mac has $ver." "Rayman 3 macOS Builder demande macOS 11 ou plus récent. Ce Mac a macOS $ver."
  exit 1
fi

# 2. The developer tools, checked BEFORE python3 or clang: a missing tool's placeholder opens a system window.
tools_missing=0
if [[ ${R3_BUILDER_TEST:-} == tools ]]; then tools_missing=1
elif ! xcode-select -p >/dev/null 2>&1; then tools_missing=1
elif ! xcrun --find clang >/dev/null 2>&1; then tools_missing=1
fi
if (( tools_missing )); then
  say "This needs Apple's Command Line Tools, which are not installed. Press Return to open Apple's installer for them." \
      "Cet outil a besoin des Outils en ligne de commande d’Apple, qui ne sont pas installés. Appuyez sur Retour pour ouvrir l’installation proposée par Apple."
  if [[ ! -t 0 ]]; then
    say "No terminal to answer in, so nothing was installed. Run this command again in Terminal." \
        "Aucun terminal pour répondre : rien n’a été installé. Relancez cette commande dans Terminal."
    exit 1
  fi
  read -r _
  if [[ ${R3_BUILDER_TEST:-} == tools ]]; then
    print -r -- "[test] would run: xcode-select --install"
  else
    xcode-select --install
  fi
  say "Run the same command again when it is finished." "Relancez la même commande quand l’installation est terminée."
  exit 1
fi

# 3. A licence that was not accepted.
lic=$(xcrun clang --version 2>&1); lic_status=$?
if [[ ${R3_BUILDER_TEST:-} == license ]] || print -r -- "$lic" | grep -qi 'license'; then
  say "Apple's licence for the developer tools is not accepted yet. Run this yourself in Terminal, then run this command again: sudo xcodebuild -license accept" \
      "La licence des outils de développement d’Apple n’est pas encore acceptée. Lancez vous-même cette commande dans Terminal, puis relancez celle-ci : sudo xcodebuild -license accept"
  exit 1
elif (( lic_status )); then
  say "Apple's developer tools do not answer: $lic" "Les outils de développement d’Apple ne répondent pas : $lic"
  exit 1
fi

# 4. Compile the window only when it is missing or older than its source. A stopped compile leaves nothing broken.
mkdir -p "$WORK/window" || exit 1
if [[ ! -x $EXE || $SRC -nt $EXE ]]; then
  say "Preparing Rayman 3 macOS Builder (once, about ten seconds)…" "Préparation de Rayman 3 macOS Builder (une fois, une dizaine de secondes)…"
  TMP="$WORK/window/.Rayman 3 macOS Builder.tmp.app"
  rm -rf "$TMP"
  mkdir -p "$TMP/Contents/MacOS" || exit 1
  if ! clang -fobjc-arc -Wall -mmacosx-version-min=11.0 -framework Cocoa -o "$TMP/Contents/MacOS/Rayman 3 macOS Builder" "$SRC"; then
    rm -rf "$TMP"
    say "The window could not be compiled. Nothing was started." "La fenêtre n’a pas pu être compilée. Rien n’a été lancé."
    exit 1
  fi
  cat > "$TMP/Contents/Info.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
  <key>CFBundleName</key><string>Rayman 3 macOS Builder</string>
  <key>CFBundleDisplayName</key><string>Rayman 3 macOS Builder</string>
  <key>CFBundleExecutable</key><string>Rayman 3 macOS Builder</string>
  <key>CFBundleIdentifier</key><string>local.r3builder</string>
  <key>CFBundlePackageType</key><string>APPL</string>
  <key>CFBundleShortVersionString</key><string>1.0</string>
  <key>CFBundleVersion</key><string>1</string>
  <key>LSMinimumSystemVersion</key><string>11.0</string>
  <key>NSHighResolutionCapable</key><true/>
  <key>NSPrincipalClass</key><string>NSApplication</string>
</dict>
</plist>
PLIST
  codesign --force --sign - "$TMP" >/dev/null 2>&1 || { rm -rf "$TMP"; say "The window could not be signed. Nothing was started." "La fenêtre n’a pas pu être signée. Rien n’a été lancé."; exit 1; }
  rm -rf "$APP"
  mv "$TMP" "$APP" || exit 1
fi

# 5. Start it in the background, so that Terminal can be closed.
if [[ ${R3_BUILDER_NOSTART:-} == 1 ]]; then
  say "Rayman 3 macOS Builder is ready (not started, test mode)." "Rayman 3 macOS Builder est prêt (non lancé, mode test)."
  exit 0
fi
R3_BUILDER_ROOT="$ROOT" nohup "$EXE" >/dev/null 2>&1 &
disown
