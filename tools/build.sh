#!/bin/zsh
# Build build/rayman3 from the game's own Rayman3.exe and binkw32.dll and the kit. The work and the PK_... settings are in the kit's tools/build.sh.
# PK_KIT: the kit's folder (default kit, else ../PortKit)
set -e -o pipefail
cd ${0:a:h:h}; unset SDKROOT
[[ -d kit ]] && KIT=$PWD/kit || KIT=$PWD/../PortKit; KIT=${PK_KIT:-$KIT}; KIT=${KIT:A}
NAME=rayman3; EXE=Rayman3.exe; LIBS=(binkw32.dll bink); PARTS=(window3d d3d8 dsound dinput trophies)
FRAMEWORKS=(Metal QuartzCore AudioToolbox CoreAudio Security GameController CoreHaptics Carbon)
source $KIT/tools/build.sh
