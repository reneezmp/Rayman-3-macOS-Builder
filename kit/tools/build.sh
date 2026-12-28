# Builds a game from its own program files and the kit. A game's tools/build.sh sets these and then sources this file from the project's folder:
#   NAME    the program to make (build/<NAME>)          EXE    the game's program, in its folder
#   LIBS    the game's own libraries that are translated too: (FILE.DLL name ...); name is the table's (PkGame.libs)
#   PARTS   the kit's folders in runtime/ that this game needs        FRAMEWORKS   the Mac's frameworks for them, besides AppKit
#   MODULES libraries inside the game's data files, see tools/modules.py: (marker file ...); files may be patterns
#   KIT     the kit's folder                            SSE    1: the program needs a CPU with SSE
# From outside:
# PK_GAME, PK_BUILD: the folders of the game's files and of the results (default private/game and build)
# PK_CHIPS: arm64, x86_64 or both (default: this Mac's). PK_EXPECT: a file with the hash that the translation must have.
# Lines that begin with @ tell the builder's window how far the work is.
B=${PK_BUILD:-$PWD/build}; B=${B:A}; G=${PK_GAME:-$PWD/private/game}; G=${G:A}
[[ -f $G/$EXE ]] || { echo "Cannot find $G/$EXE" >&2; exit 1 }
arches=(${=PK_CHIPS:-$(uname -m)}); mkdir -p $B
translate() { # program folder recomp options...: decode and translate one of the game's files when something changed
  local f=$1 g=$2; shift 2
  if [[ ! $g.pkl -nt $KIT/tools/decode.py || ! $g.pkl -nt $KIT/tools/x86dis.py || ! $g.pkl -nt $f ]]; then /usr/bin/python3 -I $KIT/tools/decode.py $f $g.pkl; fi
  [[ $g/done -nt $g.pkl && $g/done -nt $KIT/tools/recomp.py && $g/done -nt game/hooks.json ]] && return 0
  mkdir -p $g; /usr/bin/python3 -I $KIT/tools/recomp.py $g.pkl $g $@; touch $g/done
}
run=(); images=(gen)
translate $G/$EXE $B/gen --hooks game/hooks.json ${SSE:+--sse} & run+=($!)
for f n in $LIBS; do images+=($n); translate $G/$f $B/$n --table $n ${SSE:+--sse} & run+=($!); done
if (( ${#MODULES} )); then
  mf=($G/$~^MODULES[2,-1]); new=(); for f in $mf $KIT/tools/modules.py; do [[ $B/modules/modules.txt -nt $f ]] || new+=($f); done
  (( ${#new} )) && /usr/bin/python3 -I $KIT/tools/modules.py $B/modules $MODULES[1] $mf
  while read n id size rest; do
    images+=(m$n); while (( ${#$(jobs -r)} && $(jobs -r | wc -l) >= $(sysctl -n hw.ncpu) )); do sleep 0.02; done
    translate $B/modules/$n.dll $B/m$n --table m$n --moving ${SSE:+--sse} > /dev/null & run+=($!)
  done < $B/modules/modules.txt
  images+=(mlist); mkdir -p $B/mlist
  { print -r '#include "game.h"'; awk '{printf "extern const PkEntry m%d_table[]; extern const int m%d_table_n; extern u32 m%d_base;\n",$1,$1,$1}' $B/modules/modules.txt
    print 'const PkModule pk_modules[]={'; awk '{printf "{0x%sull,0x%s,m%d_table,&m%d_table_n,&m%d_base},\n",$2,$3,$1,$1,$1}' $B/modules/modules.txt; print '{0}};' } > $B/mlist/new
  cmp -s $B/mlist/new $B/mlist/table.c || cp $B/mlist/new $B/mlist/table.c; for f in part_000.c funcs.h; do [[ -f $B/mlist/$f ]] || print '/* nothing */' > $B/mlist/$f; done
fi
for p in $run; do wait $p; done
if [[ -n $PK_EXPECT && $(/usr/bin/python3 -I $KIT/builder/translation_hash.py $B $images) != $(<$PK_EXPECT) ]]; then echo @wrong-translation; exit 1; fi
dirs=($KIT/runtime $KIT/runtime/$^PARTS $PWD/game)
gen=($B/$^images/part_*.c $B/$^images/table.c); rt=($^dirs/*.[cm](N)); heads=($^dirs/*.h(N)); echo "@translated $(( (${#gen} + ${#rt}) * ${#arches} ))"
twice=(${(u)rt:t:r}); (( ${#twice} == ${#rt} )) || { echo "two files of our own have the same name" >&2; exit 1 }
SDK=$(xcrun --sdk macosx --show-sdk-path)
typeset -A FL; FL=(arm64 "" x86_64 "-mllvm -fixup-byte-word-insts=0")
jobs_n=$(sysctl -n hw.ncpu)
one() { # arch source object header...: compile only when something changed
  local a=$1 src=$2 obj=$3 h; shift 3
  if [[ $obj -nt $src ]]; then for h in $@; do [[ $obj -nt $h ]] || break; done; [[ $obj -nt $h ]] && return 0; fi
  local x=(); [[ $src == *.m ]] && x=(-fobjc-arc); [[ $src == $B/* ]] && x=(-DPK_GENERATED)
  clang -arch $a -isysroot $SDK -mmacosx-version-min=11.0 -O2 ${=FL[$a]} $x -I$^dirs -ffp-contract=off -fno-strict-aliasing -w -c $src -o $obj || { rm -f $obj; return 1 }
}
for a in $arches; do
  mkdir -p $B/$a/$^images $B/$a/rt; fail=0; run=()
  for s in $gen; do
    one $a $s $B/$a/${s:h:t}/${s:t:r}.o $KIT/runtime/cpu.h $KIT/runtime/sse.h ${s:h}/funcs.h & run+=($!)
    (( ${#run} < jobs_n )) || { wait $run[1] || fail=1; shift run }
  done
  for s in $rt; do
    one $a $s $B/$a/rt/${s:t:r}.o $heads & run+=($!)
    (( ${#run} < jobs_n )) || { wait $run[1] || fail=1; shift run }
  done
  for p in $run; do wait $p || fail=1; done
  (( fail )) && { echo "FAIL: it does not compile" >&2; exit 1 }
  o=(); for s in $gen; do o+=($B/$a/${s:h:t}/${s:t:r}.o); done; for s in $rt; do o+=($B/$a/rt/${s:t:r}.o); done
  fw=(); for f in AppKit $FRAMEWORKS; do fw+=(-framework $f); done
  clang -arch $a -isysroot $SDK -mmacosx-version-min=11.0 $o $fw -Wl,-stack_size,0x20000000 -o $B/$a/$NAME
done
lipo -create $B/${^arches}/$NAME -output $B/$NAME
echo @compiled; echo "built $B/$NAME ($arches)"
