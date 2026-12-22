#!/bin/zsh
# Build rayman3 from the generated game code and runtime/*.c.
# R3_GAME: the installed game folder (default private/game)
# R3_BUILD: where everything is made (default build)
# R3_CHIPS: arm64, x86_64, or both separated by a space (default both)
set -e -o pipefail
cd ${0:a:h:h}
unset SDKROOT
ROOT=$PWD
GAME=${R3_GAME:-$ROOT/private/game}
GAME=${GAME:A}
BUILD=${R3_BUILD:-$ROOT/build}
BUILD=${BUILD:A}
CHIPS=${R3_CHIPS:-"arm64 x86_64"}
(( ${#CHIPS} )) || CHIPS="arm64 x86_64"
typeset -a arches
for a in ${=CHIPS}; do
  case $a in
    arm64|x86_64) arches+=($a) ;;
    *) echo "R3_CHIPS: unknown chip '$a' (use arm64 or x86_64)" >&2; exit 1 ;;
  esac
done
(( ${#arches} )) || { echo "R3_CHIPS is empty" >&2; exit 1 }
[[ -f "$GAME/Rayman3.exe" ]] || { echo "Cannot find $GAME/Rayman3.exe" >&2; exit 1 }
[[ -f "$GAME/binkw32.dll" ]] || { echo "Cannot find $GAME/binkw32.dll" >&2; exit 1 }
mkdir -p "$BUILD"
# Generated C includes "../../runtime/cpu.h".  A build outside the repository gets
# a link beside its parent, so the same generated files compile in either place.
if [[ ${BUILD:h} != $ROOT ]]; then
  if [[ -e ${BUILD:h}/runtime || -L ${BUILD:h}/runtime ]]; then
    [[ ${BUILD:h}/runtime -ef $ROOT/runtime ]] || {
      echo "The build folder's parent already has a different runtime folder: ${BUILD:h}/runtime" >&2; exit 1
    }
  else
    ln -s "$ROOT/runtime" "${BUILD:h}/runtime"
  fi
fi
if [[ ! $BUILD/cfg.pkl -nt $ROOT/tools/decode.py || ! $BUILD/cfg.pkl -nt $ROOT/tools/x86dis.py || ! $BUILD/cfg.pkl -nt $GAME/Rayman3.exe ]]; then
  /usr/bin/python3 -I "$ROOT/tools/decode.py" "$GAME/Rayman3.exe" "$BUILD/cfg.pkl"
fi
/usr/bin/python3 -I "$ROOT/tools/recomp.py" "$BUILD/cfg.pkl" "$BUILD/gen" >/dev/null
if [[ ! $BUILD/cfg-bink.pkl -nt $ROOT/tools/decode.py || ! $BUILD/cfg-bink.pkl -nt $ROOT/tools/x86dis.py || ! $BUILD/cfg-bink.pkl -nt $GAME/binkw32.dll ]]; then
  /usr/bin/python3 -I "$ROOT/tools/decode.py" "$GAME/binkw32.dll" "$BUILD/cfg-bink.pkl"
fi
/usr/bin/python3 -I "$ROOT/tools/recomp.py" "$BUILD/cfg-bink.pkl" "$BUILD/gen-bink" r3_bink >/dev/null
want=$(<"$ROOT/builder/expected.txt")
got=$(/usr/bin/python3 -I "$ROOT/builder/translation_hash.py" "$BUILD")
if [[ $got != $want ]]; then
  echo "STOP: the translated game code is not the one this version expects." >&2
  echo "expected $want" >&2
  echo "got      $got" >&2
  echo "clang:   $(clang --version 2>/dev/null | head -1)" >&2
  echo "python:  $(/usr/bin/python3 --version 2>&1)" >&2
  exit 1
fi
printf '%s\n' "$got" > "$BUILD/translation.sha256"
SDK=$(xcrun --sdk macosx --show-sdk-path 2>/dev/null) || true
[[ -n $SDK ]] || { echo "Cannot find the macOS SDK; install the Command Line Tools." >&2; exit 1 }
export SDK
for a in $arches; do
  mkdir -p "$BUILD/rel-$a" "$BUILD/game-$a" "$BUILD/rel-bink-$a"
done
typeset -A FL; FL=(arm64 "" x86_64 "-mllvm -fixup-byte-word-insts=0")
one() { # arch source object: compile only when something changed
  local a=$1 src=$2 obj=$3
  if [[ -f $obj && $obj -nt $src && $obj -nt $ROOT/runtime/cpu.h && $obj -nt $ROOT/runtime/win.h &&
        $obj -nt $ROOT/runtime/gfx.h && $obj -nt $BUILD/gen/funcs.h &&
        $obj -nt $BUILD/gen-bink/funcs.h && $obj -nt $ROOT/tools/build.sh ]]; then
    return 0
  fi
  local -a extra
  [[ $src == *.m ]] && extra=(-fobjc-arc)
  clang -arch $a -isysroot "$SDK" -mmacosx-version-min=11.0 -O2 -DR3_APP ${=FL[$a]} $extra \
    -ffp-contract=off -fno-strict-aliasing -w -c "$src" -o "$obj" || { rm -f "$obj"; return 1; }
}
fail=0; run=(); jobs=$(sysctl -n hw.ncpu)
for a in $arches; do
  for s in "$BUILD"/gen/part_*.c "$BUILD"/gen/table.c "$ROOT"/runtime/*.c "$ROOT"/runtime/*.m; do
    [[ ${s:t} == test_* ]] && continue
    d="$BUILD/rel-$a"; [[ $s == "$BUILD"/gen/* ]] && d="$BUILD/game-$a"
    one $a "$s" "$d/${s:t:r}.o" & run+=($!)
    if (( ${#run} >= jobs )); then wait $run[1] || fail=1; shift run; fi
  done
done
for p in $run; do wait $p || fail=1; done
(( fail )) && { echo "FAIL: the app does not compile" >&2; exit 1 }
for a in $arches; do
  run=()
  for s in "$BUILD"/gen-bink/part_*.c "$BUILD"/gen-bink/table.c; do
    one $a "$s" "$BUILD/rel-bink-$a/${s:t:r}.o" & run+=($!)
    if (( ${#run} >= jobs )); then wait $run[1] || fail=1; shift run; fi
  done
  for p in $run; do wait $p || fail=1; done
done
(( fail )) && { echo "FAIL: the Bink DLL does not compile" >&2; exit 1 }
for a in $arches; do
  o=()
  for s in "$BUILD"/gen/part_*.c "$BUILD"/gen/table.c; do o+=("$BUILD/game-$a/${s:t:r}.o"); done
  for s in "$ROOT"/runtime/*.c "$ROOT"/runtime/*.m; do
    [[ ${s:t} == test_* ]] && continue
    o+=("$BUILD/rel-$a/${s:t:r}.o")
  done
  for s in "$BUILD"/gen-bink/part_*.c "$BUILD"/gen-bink/table.c; do o+=("$BUILD/rel-bink-$a/${s:t:r}.o"); done
  clang -arch $a -isysroot "$SDK" -mmacosx-version-min=11.0 $o $(cat "$ROOT/runtime/link.txt") \
    -Wl,-stack_size,0x20000000 -o "$BUILD/rayman3-$a"
done
if (( ${#arches} == 1 )); then
  lipo -create "$BUILD/rayman3-${arches[1]}" -output "$BUILD/rayman3"
else
  lipo -create "$BUILD/rayman3-arm64" "$BUILD/rayman3-x86_64" -output "$BUILD/rayman3"
fi
