#!/bin/zsh
# Make {1,2,3}.icns and icons.png from the game's title.
# PK_GAME and PK_WINDOWS say where the game is; PK_BUILD says where to work.
# It never touches the owner's folders or build/Rayman3-Test.
set -e -o pipefail
cd ${0:a:h:h}
ROOT=$PWD
GAME=${PK_GAME:-$ROOT/private/game}
GAME=${GAME:A}
WINDOWS=${PK_WINDOWS:-$ROOT/private/windows}
WINDOWS=${WINDOWS:A}
BUILD=${PK_BUILD:-$ROOT/build}
BUILD=${BUILD:A}
PK_CHIPS=${PK_CHIPS:-arm64 x86_64} /bin/zsh tools/build.sh >/dev/null
work="$BUILD/icons-work"
rm -rf "$work"
mkdir -p "$work/tex" "$work/shots" "$BUILD/pictures/icons"
cp -cR "$GAME" "$work/game"
if [[ -d "$WINDOWS" ]]; then
  cp -cR "$WINDOWS" "$work/windows"
fi
# The title run needs just these keys.  A bare installer has no ubi.ini; use the
# same first-start defaults the app itself writes.
if [[ ! -f "$work/windows/Ubisoft/ubi.ini" ]]; then
  mkdir -p "$work/windows/Ubisoft"
  cat > "$work/windows/Ubisoft/ubi.ini" <<'UBI'
; Rayman 3 first-start defaults. Import Saves copies the old play folder's ubi.ini over this file.
[Rayman3]
; The game stops if any of these four keys is missing.
Gli_Mode=1 - 2048 x 1536 x 32
Adapter=0
Identifier=AEB2CDD4-6E41-43EA-941C-8361CC760781
VignettesFile=Vignette.cnt
Language=English
UBI
fi
host=$(uname -m)
( arch -$host env PK_OWNER= PK_HIDDEN=1 PK_NOVIDEO=1 PK_CLOCK=17 PK_PICTURES=526 \
    PK_WINDOW=1280x832 PK_DRAWLOG=525,525 \
    PK_TEXDUMP="$work/tex" PK_SHOTS="$work/shots" PK_SHOT_AT=525 \
    "$BUILD/rayman3" "$work/game" > "$work/title.log" 2>&1 )
/usr/bin/python3 "$ROOT/tools/icons.py" "$work" "$BUILD/pictures"
rm -rf "$work"
echo "Icons in $BUILD/pictures/icons and $BUILD/pictures/icons.png"
