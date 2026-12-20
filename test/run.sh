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
	grep -q "can't open /nonexistent: '/nonexistent' file does not exist" "$tmp/err"
	;;
echo)
	out=$(run "$bin/echo" -n a 'b c') || exit 1
	[ "$out" = "a b c" ]
	;;
ls-root)
	out=$(run "$bin/ls" -d /amd64 /rc/lib/rcmain) || exit 1
	[ "$out" = "$(printf '/amd64\n/rc/lib/rcmain')" ]
	;;
rc-pipe)
	out=$(run "$bin/rc" -c 'echo a b c | wc -w') || exit 1
	[ "$(echo $out)" = 3 ]
	;;
rc-status)
	# The child's exits string comes back through await.
	out=$(run "$bin/rc" -c 'cat /nonexistent >[2]/dev/null; echo $status') || exit 1
	case $out in *"/nonexistent' file does not exist"*) ;; *) echo "$out"; exit 1 ;; esac
	;;
bind-exec)
	# The forked child inherits the namespace and runs the bound file.
	out=$(run "$bin/rc" -c 'bind /bin/echo /bin/date; date mounted') || exit 1
	[ "$out" = mounted ]
	;;
bind-private)
	# A second process from Linux starts with the boot namespace.
	run "$bin/rc" -c 'bind /bin/echo /bin/wc' || exit 1
	out=$(echo x | run "$bin/rc" -c 'wc -l') || exit 1
	[ "$(echo $out)" = 1 ]
	;;
rfork-n)
	# A child with its own namespace does not change the parent's.
	out=$(run "$bin/rc" -c 'bind /bin/echo /bin/wc; @{rfork n; unmount /bin/wc; echo x | wc -l}; wc bound') || exit 1
	[ "$(echo $out)" = "1 bound" ]
	;;
union)
	mkdir -p "$tmp/u" && echo x > "$tmp/u/hello"
	out=$(run "$bin/rc" -c "bind -a /root$tmp/u /bin; cat /bin/hello") || exit 1
	[ "$out" = x ]
	;;
env-boot)
	out=$(run "$bin/rc" -c 'echo $objtype; date >/dev/null && echo date') || exit 1
	[ "$(echo $out)" = "amd64 date" ]
	;;
env-group)
	# A child shares the environment; rfork e gives it a copy.
	out=$(run "$bin/rc" -c '@{echo 2 >/env/y}; @{rfork e; echo 3 >/env/y; cat /env/y}; cat /env/y') || exit 1
	[ "$(echo $out)" = "3 2" ] || { echo "$out"; exit 1; }
	;;
env-private)
	# Each process from Linux gets a copy of the boot environment.
	run "$bin/rc" -c 'echo leak > /env/p9emutest' || exit 1
	out=$(run "$bin/rc" -c 'cat /env/p9emutest >[2]/dev/null || echo missing') || exit 1
	[ "$out" = missing ] || { echo "$out"; exit 1; }
	;;
nomnt)
	# rfork m blocks attach in the child and in later new namespaces.
	out=$(run "$bin/rc" -c "@{rfork nm; bind '#U' /mnt >[2]/dev/null; echo \$status; @{rfork n; bind '#U' /mnt >[2]/dev/null; echo \$status}}; bind '#U' /mnt && echo ok") || exit 1
	[ "$(echo $out)" = "bind bind ok" ] || { echo "$out"; exit 1; }
	;;
*)
	echo "unknown case $case_"
	exit 1
	;;
esac
