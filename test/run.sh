#!/bin/sh
# Run one 9front binary under p9emu: run.sh CASE P9EMU BINDIR.
# Exits 77 (skip) if BINDIR does not have the binary.
case_=$1 emu=$2 bin=$3
[ -n "$bin" ] || bin=${P9EMU_BIN:-}
tmp=$(mktemp -d) || exit 1
trap 'rm -rf "$tmp"' EXIT

need() {
	[ -n "$bin" ] && [ -f "$bin/$1" ] || { echo "no $1 in '$bin'"; exit 77; }
}

case $case_ in
cat-stdin)
	need cat
	out=$(printf 'hello\nworld\n' | "$emu" "$bin/cat") || exit 1
	[ "$out" = "$(printf 'hello\nworld')" ]
	;;
cat-file)
	need cat
	head -c 100000 /dev/urandom > "$tmp/in"
	"$emu" "$bin/cat" "$tmp/in" "$tmp/in" > "$tmp/out" || exit 1
	cat "$tmp/in" "$tmp/in" | cmp -s - "$tmp/out"
	;;
cat-missing)
	need cat
	"$emu" "$bin/cat" "$tmp/none" 2> "$tmp/err" && exit 1
	grep -q "can't open $tmp/none: file does not exist" "$tmp/err"
	;;
echo)
	need echo
	out=$("$emu" "$bin/echo" -n a 'b c') || exit 1
	[ "$out" = "a b c" ]
	;;
*)
	echo "unknown case $case_"
	exit 1
	;;
esac
