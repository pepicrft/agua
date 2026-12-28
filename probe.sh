# Builds one C file in several ways and compares each program with the first.
clang --version; ld -v 2>&1 | head -3; env | cut -d= -f1 | sort | tr '\n' ' '; echo
env | grep -E '^(SDKROOT|DEVELOPER_DIR|MACOSX_|TMPDIR|LANG|LC_)'
clang -std=gnu11 -w -O1 bootstrap/agua.c -o /tmp/agua || exit 1
T=$(mktemp -d); /tmp/agua emit tests/runtime.agua > $T/c || exit 1
P=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin
FLAGS="-O2 -ffunction-sections -fdata-sections -fno-asynchronous-unwind-tables -Wl,-dead_strip,-x"
for n in base again otherdir pathonly pathonly2 relative name; do mkdir -p $T/$n; cp $T/c $T/$n/program.c; done
full() { clang -std=gnu11 -w $EXTRA $FLAGS $T/$1/program.c -o $T/$1/$2; }
build_all() {
  full base program; cp $T/base/program $T/first
  full base program; cp $T/base/program $T/second
  full otherdir program
  full name other
  (cd $T/relative && clang -std=gnu11 -w $EXTRA $FLAGS program.c -o program)
  (cd $T/pathonly && env -i PATH=$P clang -std=gnu11 -w $EXTRA $FLAGS program.c -o program)
  (cd $T/pathonly2 && env -i PATH=$P sh -c 'clang -std=gnu11 -w "$@" program.c -o program' sh $EXTRA $FLAGS)
}
show() { otool -l $1 > $1.load; codesign -dvvv $1 > $1.sign 2>&1; }
compare() {
  if cmp -s $T/first $2; then echo "$1: same"; else
    echo "$1: $(cmp -l $T/first $2 | wc -l) bytes differ, sizes $(stat -f %z $T/first) $(stat -f %z $2)"
    show $T/first; show $2
    diff $T/first.load $2.load | head -20; diff $T/first.sign $2.sign | head -20
  fi
}
for EXTRA in "" "-Wl,-reproducible" "-Wl,-no_uuid"; do
  echo "==== extra: $EXTRA"; build_all
  compare "same command again" $T/second
  compare "another folder" $T/otherdir/program
  compare "another name" $T/name/other
  compare "relative paths" $T/relative/program
  compare "only PATH" $T/pathonly/program
  compare "only PATH, through sh" $T/pathonly2/program
  $T/first </dev/null >/dev/null 2>&1; echo "runs: status $?"
done
echo "==== which tools"; type clang; env -i PATH=$P sh -c 'command -v clang; clang --version; clang -### -x c /dev/null -o x 2>&1 | tail -2'
clang -### -x c /dev/null -o x 2>&1 | tail -2
