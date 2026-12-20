#!/bin/sh
# Run one 9front binary under p9emu with its own server:
# run.sh CASE P9EMU SERVER ROOT. Exits 77 (skip) without a 9front root.
case_=$1 emu=$2 srv=$3 root=${4:-${P9EMU_ROOT:-}}
[ -n "$root" ] && [ -d "$root/amd64/bin" ] || { echo "no 9front root in '$root'"; exit 77; }
bin=$root/amd64/bin
tmp=$(mktemp -d) || exit 1
sock=$tmp/sock
"$srv" -r "$root" -s "$sock" 2> "$tmp/server.log" &
spid=$!
trap 'kill $spid 2>/dev/null; rm -rf "$tmp"' EXIT

# Wait for the socket, up to 5 s.
i=0
while [ ! -S "$sock" ]; do
	i=$((i + 1))
	[ $i -gt 500 ] && { echo "server did not start"; cat "$tmp/server.log"; exit 1; }
	kill -0 $spid 2>/dev/null || { echo "server died"; cat "$tmp/server.log"; exit 1; }
	sleep 0.01
done

run() {
	"$emu" -s "$sock" "$@"
}

case $case_ in
cat-stdin)
	out=$(printf 'hello\nworld\n' | run "$bin/cat") || exit 1
	[ "$out" = "$(printf 'hello\nworld')" ]
	;;
cat-file)
	# Host files are under /root in the namespace.
	head -c 200000 /dev/urandom > "$tmp/in"
	run "$bin/cat" "/root$tmp/in" "/root$tmp/in" > "$tmp/out" || exit 1
	cat "$tmp/in" "$tmp/in" | cmp -s - "$tmp/out"
	;;
cat-missing)
	run "$bin/cat" /nonexistent 2> "$tmp/err" && exit 1
	grep -q "can't open /nonexistent: '/nonexistent' does not exist" "$tmp/err"
	;;
echo)
	out=$(run "$bin/echo" -n a 'b c') || exit 1
	[ "$out" = "a b c" ]
	;;
ls-root)
	out=$(run "$bin/ls" -d /amd64 /rc/lib/rcmain) || exit 1
	[ "$out" = "$(printf '/amd64\n/rc/lib/rcmain')" ]
	;;
*)
	echo "unknown case $case_"
	exit 1
	;;
esac
