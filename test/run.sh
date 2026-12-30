#!/bin/sh
# SPDX-License-Identifier: ISC
# Run one 9front binary under p9emu with its own server:
# run.sh CASE P9EMU SERVER ROOT. Exits 77 (skip) without a 9front root.
case_=$1 emu=$2 srv=$3 root=${4:-${P9EMU_ROOT:-}}
cpu=${P9_CPUTYPE:-amd64}
[ -n "$root" ] && [ -d "$root/$cpu/bin" ] || { echo "no 9front root in '$root'"; exit 77; }
bin=$root/$cpu/bin
case $cpu in arm64) O=7 ;; *) O=6 ;; esac
tmp=$(mktemp -d) || exit 1
sock=$tmp/sock
SDL_VIDEODRIVER=dummy "$srv" -l "$(dirname "$0")/../rc" -r "$root" -s "$sock" > "$tmp/server.log" 2>&1 &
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
tty-cons)
	# A host tty is /dev/cons to fd2path, so rc prompts as on a console.
	command -v script >/dev/null || exit 77
	out=$(printf 'echo hi\nexit\n' | script -qc "\"$emu\" -s \"$sock\" \"$bin/rc\"" /dev/null | tr -d '\r') || exit 1
	case $out in *"% hi"*) ;; *) echo "$out"; exit 1 ;; esac
	out=$(echo 'echo hi' | run "$bin/rc") || exit 1
	[ "$out" = hi ] || { echo "$out"; exit 1; }
	;;
cat-stdin)
	out=$(printf 'hello\nworld\n' | run "$bin/cat") || exit 1
	[ "$out" = "$(printf 'hello\nworld')" ]
	;;
cat-file)
	# Host files are under /mnt/term in the namespace.
	head -c 200000 /dev/urandom > "$tmp/in"
	run "$bin/cat" "/mnt/term$tmp/in" "/mnt/term$tmp/in" > "$tmp/out" || exit 1
	cat "$tmp/in" "$tmp/in" | cmp -s - "$tmp/out"
	;;
cat-missing)
	run "$bin/cat" /nonexistent 2> "$tmp/err" && exit 1
	grep -q "can't open /nonexistent: file does not exist: '/nonexistent'" "$tmp/err"
	;;
echo)
	out=$(run "$bin/echo" -n a 'b c') || exit 1
	[ "$out" = "a b c" ]
	;;
ls-root)
	out=$(run "$bin/ls" -d /$cpu /rc/lib/rcmain) || exit 1
	[ "$out" = "$(printf '/%s\n/rc/lib/rcmain' $cpu)" ]
	;;
rc-pipe)
	out=$(run "$bin/rc" -c 'echo a b c | wc -w') || exit 1
	[ "$(echo $out)" = 3 ]
	;;
rc-status)
	# The child's exits string comes back through await.
	out=$(run "$bin/rc" -c 'cat /nonexistent >[2]/dev/null; echo $status') || exit 1
	case $out in *"file does not exist: '/nonexistent'"*) ;; *) echo "$out"; exit 1 ;; esac
	;;
wait-times)
	# The wait message has the child's CPU times, and rc's status adds them.
	out=$(run "$bin/rc" -c "time hoc -e 'x=0' -e 'for(i=0;i<2000000;i=i+1) x=x+i' >[2=1]
		cat /proc/\$pid/status") || exit 1
	set -- $out
	case "$1 $2" in 0.00u\ 0.00s) echo "$out"; exit 1 ;; *u\ *s) ;; *) echo "$out"; exit 1 ;; esac
	[ "$(echo "$out" | awk 'END { print $7 + $8 }')" -gt 0 ] || { echo "$out"; exit 1; }
	;;
env-large)
	# A value larger than one 32 KB write reaches the child.
	out=$(run "$bin/rc" -c "x=\`{seq 20000}; rc -c 'echo \$#x'") || exit 1
	[ "$out" = 20000 ]
	;;
eqlock-note)
	# A reader queued behind another reader of a pipe dies on a kill note.
	out=$(run "$bin/rc" -c '{sleep 3} | {{cat <[0=3] & c1=$apid; sleep 0.3; cat <[0=3] & c2=$apid; sleep 0.3; echo kill >/proc/$c2/note; sleep 0.3; ps | grep -c cat; echo kill >/proc/$c1/note} <[3=0]}') || exit 1
	[ "$out" = 1 ] || { echo "$out"; exit 1; }
	;;
ppid)
	# /dev/ppid and /proc/n/ppid name the parent.
	out=$(run "$bin/rc" -c 'sleep 1 & a=`{cat /proc/$apid/ppid}; b=`{cat /dev/ppid}; echo $pid $a $b') || exit 1
	set -- $out
	[ "$1" = "$2" ] && [ "$1" = "$3" ] || { echo "$out"; exit 1; }
	;;
draw-term)
	# Each p9emu started from Linux has its own window and draw clients.
	a=$(run "$bin/rc" -c "bind -a '#i' /dev; cat /dev/draw/new" | awk '{print $1}') || exit 1
	b=$(run "$bin/rc" -c "bind -a '#i' /dev; cat /dev/draw/new" | awk '{print $1}') || exit 1
	c=$(run "$bin/rc" -c "bind -a '#i' /dev; x=\`{cat /dev/draw/new}; cat /dev/draw/new" | awk '{print $1}') || exit 1
	# A new namespace in the same session shares the window, as kbdfs does.
	d=$(run "$bin/rc" -c "@{rfork n; bind -a '#i' /dev; x=\`{cat /dev/draw/new}}; bind -a '#i' /dev; cat /dev/draw/new" | awk '{print $1}') || exit 1
	[ "$a $b $c $d" = "1 1 2 2" ] || { echo "$a $b $c $d"; exit 1; }
	# The server binds #i and #m at boot. A list makes no window; an open does.
	e=$(run "$bin/rc" -c 'ls /dev/draw /dev/mouse; ls /dev/draw <[3]/dev/draw/new') || exit 1
	[ "$(echo $e)" = "/dev/draw/new /dev/mouse /dev/draw/1 /dev/draw/new" ] || { echo "$e"; exit 1; }
	;;
opt-c)
	# -c runs rc -c, with the args as $*.
	out=$(run -c 'echo $#* $1' 'a b' c) || exit 1
	[ "$out" = "2 a b" ] || { echo "$out"; exit 1; }
	run -c 'exit fail' && exit 1
	run -b cpu -c x 2>/dev/null && exit 1
	true
	;;
bin-name)
	# As rc: a name that does not start with /, ./ or ../ is in /bin.
	out=$(run rc -c 'echo ok') || exit 1
	[ "$out" = ok ] || exit 1
	run nosuchprogram 2>/dev/null && exit 1
	run /bin/echo ok2 | grep -q ok2 || exit 1
	run aux/data2s x < /dev/null | grep -q xlen || exit 1
	run ./echo x 2>/dev/null && exit 1
	true
	;;
bootfile)
	# The server's -c file sets the boot environment, as plan9.ini.
	printf '# comment\n[menu]\nfoo=bar baz\n  service=cpu\r\n' > "$tmp/plan9.ini"
	SDL_VIDEODRIVER=dummy "$srv" -c "$tmp/plan9.ini" -l "$(dirname "$0")/../rc" \
		-r "$root" -s "$tmp/c.sock" > "$tmp/c.log" 2>&1 &
	cpid=$!
	i=0
	while [ ! -S "$tmp/c.sock" ] && [ $i -lt 500 ]; do i=$((i + 1)); sleep 0.01; done
	out=$("$emu" -s "$tmp/c.sock" "$bin/rc" -c 'echo $foo/$service/$#foo')
	kill $cpid
	[ "$out" = "bar baz/cpu/1" ] || { echo "got '$out'"; cat "$tmp/c.log"; exit 1; }
	;;
srv-mirror)
	# -S: /srv and the shares as host sockets that speak 9P.
	SDL_VIDEODRIVER=dummy "$srv" -l "$(dirname "$0")/../rc" -r "$root" -S "$tmp/ns" \
		-s "$tmp/m.sock" > "$tmp/m.log" 2>&1 &
	mpid=$!
	i=0
	while [ ! -S "$tmp/m.sock" ] && [ $i -lt 500 ]; do i=$((i + 1)); sleep 0.01; done
	m() { "$emu" -s "$tmp/m.sock" "$bin/rc" -c "$1" || { echo "failed: $1"; cat "$tmp/m.log"; kill $mpid; exit 1; }; }
	m "ramfs -S 'it''s'; mount -c '/srv/it''s' /mnt; echo hello >/mnt/greet"
	a=$("$NINEP" "$tmp/ns/it's" greet) || { cat "$tmp/m.log"; kill $mpid; exit 1; }
	# Two host clients at once, each with its own 9P session.
	"$NINEP" "$tmp/ns/it's" greet > "$tmp/c1" & c=$!
	b=$("$NINEP" "$tmp/ns/it's" greet)
	wait $c
	m "mv '/srv/it''s' /srv/ram2"
	r=$("$NINEP" "$tmp/ns/ram2" greet)
	[ -e "$tmp/ns/it's" ] && { echo "old name stays"; kill $mpid; exit 1; }
	# A share goes in ns.shr. The service stays open in the share.
	m "mkdir '#σc'/sh; echo 3 > '#σc'/sh/r <>[3]/srv/ram2"
	s=$("$NINEP" "$tmp/ns.shr/sh" greet)
	m "rm /srv/ram2"
	gone=$(ls "$tmp/ns" | grep -c ram2)
	m "rm '#σc'/sh/r '#σc'/sh"
	shgone=$(ls "$tmp/ns.shr" | wc -l)
	[ "$a $b $(cat "$tmp/c1") $r $s $gone $shgone" = "hello hello hello hello hello 0 0" ] ||
		{ echo "got '$a $b $r $s $gone $shgone'"; kill $mpid; exit 1; }
	# A flush interrupts a read that blocks.
	m "bind '#|' /mnt; srvfs pipes /mnt"
	f=$("$NINEP" -f "$tmp/ns/pipes" data1)
	[ "$(echo $f)" = "tag 5 error interrupted tag 6 type 109" ] || { echo "flush: $f"; kill $mpid; exit 1; }
	"$emu" -s "$tmp/m.sock" -k
	wait $mpid
	# p9emu -k removes the mirror directories.
	[ -e "$tmp/ns" ] || [ -e "$tmp/ns.shr" ] && { echo "mirror stays after -k"; exit 1; }
	# By default the mirror is next to the socket; boot was posted first.
	"$NINEP" "$sock.srv/boot" lib/namespace | grep -q '^mount' || { echo "no default mirror"; exit 1; }
	;;
audio)
	# #A on SDL's disk driver: the bytes, the volume and the write delay.
	cp "$(dirname "$0")/p9/audio.c" "$tmp/audio.c" || exit 1
	run "$bin/rc" -c "cd /mnt/term$tmp && ${O}c audio.c && ${O}l -o audio audio.$O" || exit 1
	head -c 8192 /dev/zero | tr '\000' '\063' > "$tmp/in.raw"
	SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=disk SDL_DISKAUDIOFILE="$tmp/out.raw" \
		SDL_DISKAUDIOFILEIN="$tmp/in.raw" "$srv" -r "$root" -s "$tmp/a.sock" > "$tmp/a.log" 2>&1 &
	apid=$!
	i=0
	while [ ! -S "$tmp/a.sock" ] && [ $i -lt 500 ]; do i=$((i + 1)); sleep 0.01; done
	out=$("$emu" -s "$tmp/a.sock" "$bin/rc" -c "bind -a '#A' /dev && /mnt/term$tmp/audio")
	kill $apid
	wait $apid
	exp="master 100 100
bad 1
busy 1
timed 1
read 4096 1"
	[ "$out" = "$exp" ] || { echo "$out"; cat "$tmp/a.log"; exit 1; }
	# Full volume, then half: 0x2222 and 0x1111 samples.
	full=$(tr -cd '\042' < "$tmp/out.raw" | wc -c)
	half=$(tr -cd '\021' < "$tmp/out.raw" | wc -c)
	[ "$full $half" = "88200 17640" ] || { echo "full $full half $half"; exit 1; }
	# Without a host audio device there is no #A, as on a 9front cpu server.
	SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=nosuch "$srv" -r "$root" -s "$tmp/b.sock" > "$tmp/b.log" 2>&1 &
	bpid=$!
	i=0
	while [ ! -S "$tmp/b.sock" ] && [ $i -lt 500 ]; do i=$((i + 1)); sleep 0.01; done
	out=$("$emu" -s "$tmp/b.sock" "$bin/rc" -c "bind -a '#A' /dev >[2=1]")
	kill $bpid
	case $out in *'no free devices'*) ;; *) echo "got '$out'"; exit 1 ;; esac
	;;
bootns)
	# "bootns" in a ctl file sets the namespace and env of later clients.
	SDL_VIDEODRIVER=dummy "$srv" -r "$root" -s "$tmp/n.sock" > "$tmp/n.log" 2>&1 &
	npid=$!
	i=0
	while [ ! -S "$tmp/n.sock" ] && [ $i -lt 500 ]; do i=$((i + 1)); sleep 0.01; done
	before=$("$emu" -s "$tmp/n.sock" "$bin/rc" -c 'rfork ne; bootvar=set; bind /env /n; echo bootns >/proc/$pid/ctl; ls /n | grep -c cputype')
	after=$("$emu" -s "$tmp/n.sock" "$bin/rc" -c 'ls /n | grep -c cputype; echo $bootvar')
	other=$("$emu" -s "$tmp/n.sock" "$bin/rc" -c '@{rfork n; echo bootns >/proc/$pid/ctl} >[2=1]; echo -n x' 2>&1)
	kill $npid
	after=$(echo $after)
	[ "$before/$after" = "1/1 set" ] || { echo "got '$before/$after'"; cat "$tmp/n.log"; exit 1; }
	# A writer in another namespace cannot set it.
	case $other in *permission*) ;; *) echo "got '$other'"; exit 1 ;; esac
	;;
announce-addr)
	# With -A, an announce on a given address listens on that address only.
	command -v ss >/dev/null || exit 77
	SDL_VIDEODRIVER=dummy "$srv" -A -r "$root" -s "$tmp/a.sock" > "$tmp/a.log" 2>&1 &
	apid=$!
	i=0
	while [ ! -S "$tmp/a.sock" ] && [ $i -lt 500 ]; do i=$((i + 1)); sleep 0.01; done
	port=$((40000 + $$ % 20000))
	"$emu" -s "$tmp/a.sock" "$bin/aux/listen1" -t "tcp!127.0.0.1!$port" "$bin/echo" > /dev/null 2>&1 &
	for i in $(seq 1 50); do
		ss -ltnH "sport = :$port" | grep -q . && break
		sleep 0.1
	done
	out=$(ss -ltnH "sport = :$port" | awk '{print $4}')
	kill $apid
	[ "$out" = "127.0.0.1:$port" ] || { echo "got '$out'"; exit 1; }
	;;
x-lost)
	# When X closes the window connection, the server ends the windows'
	# sessions and goes on.
	command -v Xvfb >/dev/null && command -v xdotool >/dev/null || exit 77
	exec 4>"$tmp/xfd"
	Xvfb -displayfd 4 -nolisten tcp > "$tmp/xvfb.log" 2>&1 &
	xpid=$!
	trap 'kill $spid $xpid 2>/dev/null; rm -rf "$tmp"' EXIT
	i=0
	while [ ! -s "$tmp/xfd" ] && [ $i -lt 500 ]; do i=$((i + 1)); sleep 0.01; done
	export DISPLAY=":$(cat "$tmp/xfd")"
	"$srv" -l "$(dirname "$0")/../rc" -r "$root" -s "$tmp/x.sock" > "$tmp/x.log" 2>&1 &
	xs=$!
	trap 'kill $spid $xpid $xs 2>/dev/null; rm -rf "$tmp"' EXIT
	i=0
	while [ ! -S "$tmp/x.sock" ] && [ $i -lt 500 ]; do i=$((i + 1)); sleep 0.01; done
	"$emu" -s "$tmp/x.sock" "$bin/rc" -c "bind -a '#i' /dev; x=\`{cat /dev/draw/new}; sleep 60" &
	cpid=$!
	w=$(xdotool search --sync --name '^p9emu$' | head -1)
	[ -n "$w" ] || { cat "$tmp/x.log"; exit 1; }
	xdotool windowkill "$w"
	wait $cpid && exit 1
	kill -0 $xs || { cat "$tmp/x.log"; exit 1; }
	out=$("$emu" -s "$tmp/x.sock" "$bin/rc" -c 'echo ok') || exit 1
	[ "$out" = ok ] || exit 1
	"$emu" -s "$tmp/x.sock" "$bin/rc" -c "bind -a '#i' /dev; cat /dev/draw/new" 2>/dev/null && exit 1
	grep -q 'lost the display' "$tmp/x.log" || { cat "$tmp/x.log"; exit 1; }
	true
	;;
server-log)
	# A started server keeps the log of the server before as .log.old.
	export P9EMU_SOCK="$tmp/log.sock" P9EMU_ROOT="$root"
	echo last-server > "$tmp/log.sock.log"
	"$emu" rc -c 'echo ok' > /dev/null || exit 1
	grep -q last-server "$tmp/log.sock.log.old" || exit 1
	grep -q last-server "$tmp/log.sock.log" && exit 1
	# A second server on the socket fails into the same log.
	"$srv" -s "$tmp/log.sock" 2>> "$tmp/log.sock.log" && exit 1
	grep -q last-server "$tmp/log.sock.log.old" || exit 1
	grep -q 'a server runs on' "$tmp/log.sock.log" || exit 1
	"$emu" -k || exit 1
	exit 0
	;;
autostart)
	# Without a server, p9emu starts one; -k stops it.
	export P9EMU_SOCK="$tmp/auto.sock" P9EMU_ROOT="$root"
	out=$("$emu" rc -c 'echo ok') || exit 1
	[ "$out" = ok ] || exit 1
	"$emu" -k || exit 1
	sleep 0.5
	"$emu" -k 2>/dev/null && exit 1
	exit 0
	;;
boot-int)
	# SIGINT to p9emu -b ends every process of its session.
	(sleep 30 | env --default-signal=INT "$emu" -s "$sock" -b cpu > "$tmp/out" 2>&1) >/dev/null 2>&1 &
	for i in $(seq 1 50); do
		run "$bin/rc" -c 'ps' 2>/dev/null | grep -q ' init$' && break
		sleep 0.1
	done
	pid=$(pgrep -f "^p9emu: /$cpu/init" -s 0 | head -1)
	[ -n "$pid" ] || { echo "no init"; exit 1; }
	kill -INT "$pid"
	sleep 1
	out=$(run "$bin/rc" -c 'ps') || { echo "server died"; exit 1; }
	n=$(echo "$out" | grep -cv ' ps$')
	[ "$n" = 0 ] || { echo "$out"; exit 1; }
	;;
root-mtpt)
	# An empty mount point of #/ reads as an empty directory.
	out=$(run "$bin/rc" -c 'ls /net.alt; echo status $status') || exit 1
	[ "$out" = "status " ] || { echo "$out"; exit 1; }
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
	out=$(run "$bin/rc" -c "bind -a /mnt/term$tmp/u /bin; cat /bin/hello") || exit 1
	[ "$out" = x ]
	;;
intr)
	# The ctl messages interrupt and nointerrupt.
	cp "$(dirname "$0")/p9/intr.c" "$tmp/intr.c" || exit 1
	out=$(run "$bin/rc" -c "cd /mnt/term$tmp && ${O}c intr.c && ${O}l -o intr intr.$O && ./intr") || exit 1
	[ "$(echo $out)" = "blocked -1 pending -1 interrupted cleared 1" ] || { echo "$out"; exit 1; }
	;;
ctl)
	# The other ctl messages: stop, start, hang, close, pri, admit.
	cp "$(dirname "$0")/p9/ctl.c" "$tmp/ctl.c" || exit 1
	out=$(run "$bin/rc" -c "cd /mnt/term$tmp && ${O}c ctl.c && ${O}l -o ctl ctl.$O && ./ctl") || exit 1
	exp="spin Stopped Running
killed gone
naps Stopped Stopped
hang Stopped
hung
close 1
pri 5
period 1 admit p9emu: no real-time scheduler
bogus fails"
	[ "$out" = "$exp" ] || { echo "$out"; exit 1; }
	;;
acid-new)
	# acid new(): stop at exec, a breakpoint at main, then run to exit.
	cat >"$tmp/new.rc" <<'EOF2'
echo 'new()
lstk()
cont()' | acid /bin/echo >[2=1] | sed 's/^acid: //'
EOF2
	out=$(run "$bin/rc" "/mnt/term$tmp/new.rc") || exit 1
	echo "$out" | grep -q '^[0-9]*: system call	_main	' &&
	echo "$out" | grep -q '^[0-9]*: breakpoint	main+' &&
	echo "$out" | grep -q '^main(argc=' &&
	echo "$out" | grep -q 'startstop: process exited' || { echo "$out"; exit 1; }
	;;
bigwrite)
	# Writes of more than the socket message: to a file and to a pipe.
	cp "$(dirname "$0")/p9/bigwrite.c" "$tmp/bigwrite.c" || exit 1
	out=$(run "$bin/rc" -c "cd /mnt/term$tmp && ${O}c bigwrite.c && ${O}l -o bigwrite bigwrite.$O && ./bigwrite") || exit 1
	exp="file 1 1
pipe 1"
	[ "$out" = "$exp" ] || { echo "$out"; exit 1; }
	;;
dbg)
	# regs, fpregs, mem, segment and text of a stopped process.
	cp "$(dirname "$0")/p9/dbg.c" "$tmp/dbg.c" || exit 1
	out=$(run "$bin/rc" -c "cd /mnt/term$tmp && ${O}c dbg.c && ${O}l -o dbg dbg.$O && ./dbg") || exit 1
	exp="segment Stack Text
regs 1 pc in spin 1
fpregs 1
text 1
mem 7
jumped 7"
	[ "$out" = "$exp" ] || { echo "$out"; exit 1; }
	;;
nsec)
	cp "$(dirname "$0")/p9/nsec.c" "$tmp/nsec.c" || exit 1
	out=$(run "$bin/rc" -c "cd /mnt/term$tmp && ${O}c nsec.c && ${O}l -o nsec nsec.$O && ./nsec") || exit 1
	[ "$out" = "step 1" ] || { echo "$out"; exit 1; }
	;;
broken)
	# A fault with no note handler, or a handler returning NDFLT: Broken
	# until kill, as on 9front.
	cp "$(dirname "$0")/p9/broken.c" "$tmp/broken.c" || exit 1
	out=$(run "$bin/rc" -c "cd /mnt/term$tmp && ${O}c broken.c && ${O}l -o broken broken.$O && ./broken") || exit 1
	exp="state Broken
regs 1 pc in crash 1
mem 5
note 0
after note 1
oldest gone 1
ndflt state Broken
ndflt regs 1 pc in crash 1
alarm state Broken"
	[ "$out" = "$exp" ] || { echo "$out"; exit 1; }
	;;
udp)
	# A UDP announce with headers, as ndb/dns uses it.
	cp "$(dirname "$0")/p9/udp.c" "$tmp/udp.c" || exit 1
	out=$(run "$bin/rc" -c "cd /mnt/term$tmp && ${O}c udp.c && ${O}l -o udp udp.$O && ./udp") || exit 1
	exp="got ping from loopback 1
reply pong"
	[ "$out" = "$exp" ] || { echo "$out"; exit 1; }
	;;
acid)
	# acid: a stack trace of a process in a syscall, and leak.
	[ -f "$root/sys/src/libc/port/pool.c" ] || exit 77
	cat >"$tmp/lk.c" <<'EOF2'
#include <u.h>
#include <libc.h>

void
leakit(void)
{
	malloc(100);
	malloc(200);
}

void
main(void)
{
	leakit();
	sleep(100000);
	exits(nil);
}
EOF2
	cat >"$tmp/acid.rc" <<EOF2
cd /mnt/term$tmp
${O}c lk.c && ${O}l -o lk lk.$O || exit 1
${O}c -a /sys/src/libc/port/pool.c >pool.$cpu.acid || exit 1
bind -b . /sys/src/libc/port
./lk &
p=\$apid
sleep 0.3
echo 'stk()' | acid \$p | awk '{sub(/^acid: /, "")} /^[a-z_]+[(+]/{split(\$0, a, /[(+]/); print a[1]}'
leak -s \$p | grep -c '^src'
echo kill >/proc/\$p/ctl
EOF2
	out=$(run "$bin/rc" "/mnt/term$tmp/acid.rc") || exit 1
	exp="sleep
main
_callmain
1"
	[ "$out" = "$exp" ] || { echo "$out"; exit 1; }
	;;
title)
	# A write to /proc/n/args renames the host process, as ps shows it.
	"$emu" -s "$sock" "$bin/rc" -c 'echo -n hello >/proc/$pid/args; sleep 2; echo' >/dev/null 2>&1 &
	c=$!
	for i in $(seq 30); do
		tr '\0' ' ' </proc/$c/cmdline | grep -q 'rc \[hello\]' && break
		sleep 0.1
	done
	t=$(tr '\0' ' ' </proc/$c/cmdline)
	wait $c
	case $t in "p9emu: rc [hello]"*) ;; *) echo "$t"; exit 1 ;; esac
	;;
env-boot)
	out=$(run "$bin/rc" -c 'echo $objtype; date >/dev/null && echo date; echo $home') || exit 1
	[ "$(echo $out)" = "$cpu date /usr/$(id -un)" ] || { echo "$out"; exit 1; }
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
	case $(echo $out) in "bind "*": bind bind "*": bind ok") ;; *) echo "$out"; exit 1 ;; esac
	;;
note-pipe)
	# The server posts "sys: write on closed pipe" to the writer.
	out=$(run "$bin/rc" -c 'seq 1 1000000 | sed 1q >/dev/null; echo $status') || exit 1
	case $out in "seq "*": sys: write on closed pipe pc=0x"*) ;; *) echo "$out"; exit 1 ;; esac
	;;
note-sigint)
	# Start the client as a shell job: its own process group, and SIGINT
	# not ignored. sh ignores it in a background command.
	command -v setsid >/dev/null || exit 77
	env --default-signal=INT true 2>/dev/null || exit 77
	cp "$(dirname "$0")/p9/notes.c" "$tmp/notes.c" || exit 1
	run "$bin/rc" -c "cd /mnt/term$tmp && ${O}c notes.c && ${O}l -o notes notes.$O" || exit 1
	mkfifo "$tmp/fifo" || exit 1
	exec 3<>"$tmp/fifo"
	for m in block stdin; do
		setsid env --default-signal=INT "$emu" -s "$sock" "$bin/rc" -c "fn sigint { echo caught }; /mnt/term$tmp/notes $m; echo after" \
			<&3 > "$tmp/out" &
		c=$!
		for i in $(seq 50); do grep -q ready "$tmp/out" && break; sleep 0.1; done
		kill -INT -$c
		for i in $(seq 50); do kill -0 $c 2>/dev/null || break; sleep 0.1; done
		kill -KILL -$c 2>/dev/null
		exp="ready note: interrupt read interrupted: interrupted caught after "
		[ "$(tr '\n' ' ' < "$tmp/out")" = "$exp" ] || { echo "$m:"; cat "$tmp/out"; exit 1; }
	done
	;;
proc-note)
	# /proc/n/note pops a pending note, even while the handler is blocked.
	cp "$(dirname "$0")/p9/procnote.c" "$tmp/procnote.c" || exit 1
	out=$(run "$bin/rc" -c "cd /mnt/term$tmp && ${O}c procnote.c && ${O}l -o procnote procnote.$O && ./procnote") || exit 1
	exp="note 6 hello
empty 0
gone 1"
	[ "$out" = "$exp" ] || { echo "$out"; exit 1; }
	# A debugger stopped at a note pops it: the handler does not see it.
	cp "$(dirname "$0")/p9/procnote2.c" "$tmp/procnote2.c" || exit 1
	out=$(run "$bin/rc" -c "cd /mnt/term$tmp && ${O}c procnote2.c && ${O}l -o procnote2 procnote2.$O && ./procnote2") || exit 1
	exp="stopped note hello
next note b"
	[ "$out" = "$exp" ] || { echo "$out"; exit 1; }
	;;
note-cc)
	# Build a test program with 9front's compiler, then check alarm and faults.
	cp "$(dirname "$0")/p9/notes.c" "$tmp/notes.c" || exit 1
	out=$(run "$bin/rc" -c "cd /mnt/term$tmp && ${O}c notes.c && ${O}l -o notes notes.$O &&
		./notes alarm; ./notes fault; echo \$status") || exit 1
	exp="note: alarm
sleep interrupted: interrupted
note: sys: trap: fault write addr=0x8 pc=0x"
	case $out in "$exp"*"notes "*": fault handled") ;; *) echo "$out"; exit 1 ;; esac
	;;
avx-note)
	# noted restores the upper halves of the ymm registers, and fpregs has them.
	[ "$O" = 6 ] && grep -qw avx2 /proc/cpuinfo || exit 77
	cp "$(dirname "$0")/p9/avxnote.c" "$(dirname "$0")/p9/ymm.s" "$tmp/" || exit 1
	out=$(run "$bin/rc" -c "cd /mnt/term$tmp && 6c avxnote.c && 6a ymm.s && 6l -o avxnote avxnote.6 ymm.6 && ./avxnote && ./avxnote dbg") || exit 1
	exp="got 1 ff 32
fpregs 832 ff 32
child ff 5a 5a"
	[ "$out" = "$exp" ] || { echo "$out"; exit 1; }
	;;
threads)
	# libthread: RFMEM procs share memory; a fork without RFMEM does not.
	cp "$(dirname "$0")/p9/threads.c" "$tmp/threads.c" || exit 1
	out=$(run "$bin/rc" -c "cd /mnt/term$tmp && ${O}c threads.c && ${O}l -o threads threads.$O && ./threads") || exit 1
	[ "$(echo $out)" = "counter 4000 pids differ 1 child 1 [] private 1" ] || { echo "$out"; exit 1; }
	;;
fork-copy)
	# A fork without RFMEM copies the memory of one moment.
	cp "$(dirname "$0")/p9/forkcopy.c" "$tmp/forkcopy.c" || exit 1
	out=$(run "$bin/rc" -c "cd /mnt/term$tmp && ${O}c forkcopy.c && ${O}l -o forkcopy forkcopy.$O && ./forkcopy") || exit 1
	[ "$out" = "torn 0" ] || { echo "$out"; exit 1; }
	;;
draw)
	# devdraw on SDL's dummy screen: draw, read back, and mouse input.
	cp "$(dirname "$0")/p9/draw.c" "$tmp/draw.c" || exit 1
	out=$(run "$bin/rc" -c "cd /mnt/term$tmp && ${O}c draw.c && ${O}l -o draw draw.$O &&
		bind -a '#i' /dev && bind -a '#m' /dev && ./draw &&
		<>/dev/mouse {echo -n 'A 30 40 1' >/dev/mousein; read -c 37}") || exit 1
	case $(echo $out) in "x8r8g8b8 1024 768 ff0000 m 30 40 1") ;; *) echo "$out"; exit 1 ;; esac
	;;
flush-wait)
	# Only a flush of a large area waits for the frame to show.
	cp "$(dirname "$0")/p9/flushwait.c" "$tmp/flushwait.c" || exit 1
	out=$(run "$bin/rc" -c "cd /mnt/term$tmp && ${O}c flushwait.c && ${O}l -o flushwait flushwait.$O && ./flushwait") || exit 1
	[ "$out" = "small fast big waits" ] || { echo "$out"; exit 1; }
	;;
srv)
	# An fd posted in /srv opens from another process.
	run "$bin/rc" -c 'echo hello > /tmp/srvtest; echo 3 > /srv/p9emutest <[3]/tmp/srvtest' || exit 1
	out=$(run "$bin/rc" -c 'cat /srv/p9emutest; rm /srv/p9emutest; ls /srv') || exit 1
	[ "$(echo $out)" = "hello /srv/boot /srv/clone" ] || { echo "$out"; exit 1; }
	;;
shr)
	# A share in #σc is a union of mounts that every namespace sees.
	run "$bin/rc" -c "mkdir '#σc'/p9emutest; ramfs -S p9emushr; echo 3 > '#σc'/p9emutest/ram <>[3]/srv/p9emushr; rm /srv/p9emushr; echo hello > /shr/p9emutest/greet" || exit 1
	out=$(run "$bin/rc" -c "rfork n; cat /shr/p9emutest/greet; ls '#σc'/p9emutest; rm '#σc'/p9emutest >[2=1]; rm '#σc'/p9emutest/ram '#σc'/p9emutest; ls /shr") || exit 1
	[ "$(echo $out)" = "hello '#σc/p9emutest/ram' rm: #σc/p9emutest: directory not empty" ] || { echo "$out"; exit 1; }
	# A remove shuts down the server, also while the mount point is open.
	out=$(run "$bin/rc" -c "ramfs -S p9emushr; mkdir '#σc'/p9emutest; {echo 3 >[1=7] <>[3]/srv/p9emushr; rm /srv/p9emushr; ps | grep -c ramfs; rm '#σc'/p9emutest/ram; sleep 1; ps | grep -c ramfs} >[7]'#σc'/p9emutest/ram; rm '#σc'/p9emutest") || exit 1
	[ "$(echo $out)" = "1 0" ] || { echo "$out"; exit 1; }
	;;
dup)
	out=$(run "$bin/rc" -c 'echo hi >/fd/1; cat /fd/1ctl') || exit 1
	case $out in "hi
  1 rw L"*) ;; *) echo "$out"; exit 1 ;; esac
	;;
proc-ps)
	out=$(run "$bin/rc" -c "ps; grep -c '^bind -c #e /env\$' /proc/\$pid/ns") || exit 1
	case $(echo $out) in *" Await rc "*" Pread ps 1") ;; *) echo "$out"; exit 1 ;; esac
	# The memory size of rc, from /proc/n/status.
	echo "$out" | grep -Eq ' [1-9][0-9]*K +Await +rc$' || { echo "$out"; exit 1; }
	;;
proc-status)
	cp "$(dirname "$0")/p9/procstat.c" "$tmp/procstat.c" || exit 1
	out=$(run "$bin/rc" -c "cd /mnt/term$tmp && ${O}c procstat.c && ${O}l -o procstat procstat.$O && ./procstat") || exit 1
	exp="utime 1
owner 1"
	[ "$out" = "$exp" ] || { echo "$out"; exit 1; }
	;;
proc-files)
	# /proc/n/proc, wait, profile and syscall.
	cp "$(dirname "$0")/p9/procfiles.c" "$tmp/procfiles.c" || exit 1
	out=$(run "$bin/rc" -c "cd /mnt/term$tmp && ${O}c procfiles.c && ${O}l -o procfiles procfiles.$O && ./procfiles") || exit 1
	exp="proc 1
wait 1 1
profile 1 1 1
entry 1
return 1"
	[ "$out" = "$exp" ] || { echo "$out"; exit 1; }
	;;
proc-kill)
	# Another process kills sleep with ctl, then with a note to its group.
	for w in 'echo kill > /proc/$p/ctl' 'echo interrupt > /proc/$p/notepg'; do
		# notepg reaches rc too: fn sigint keeps it running.
		run "$bin/rc" -c 'fn sigint {}; sleep 100; echo $status' > "$tmp/out" &
		c=$!
		for i in $(seq 50); do
			p=$(run "$bin/ps" | awk '$NF == "sleep" { print $2 }')
			[ -n "$p" ] && break
			sleep 0.1
		done
		run "$bin/rc" -c "p=$p; $w" || exit 1
		wait $c
		echo "$(cat "$tmp/out")" >> "$tmp/all"
	done
	case $(tr '\n' ' ' < "$tmp/all") in "sleep "*": sys: killed sleep "*": interrupt ") ;; *) cat "$tmp/all"; exit 1 ;; esac
	;;
newns)
	# auth/newns builds the namespace from 9front's /lib/namespace.
	out=$(run "$bin/auth/newns" /bin/rc -c "grep -c '^mount -C .* /root' /proc/\$pid/ns; ls -d /n /mnt /shr") || exit 1
	[ "$(echo $out)" = "1 /mnt /n /shr" ] || { echo "$out"; exit 1; }
	;;
srv-boot)
	# A process can only become none, and exec keeps the user.
	out=$(run "$bin/rc" -c 'mount -C /srv/boot /n; ls /n/'$cpu'/bin/rc; cat /dev/user; echo
		echo -n bob >/dev/user >[2]/dev/null && echo bad; auth/none cat /dev/user') || exit 1
	case $(echo $out) in "/n/$cpu/bin/rc $USER none") ;; *) echo "$out"; exit 1 ;; esac
	;;
boot)
	# p9emuboot starts factotum, then init runs cpurc and reads commands.
	# An ntp address keeps timesync from a DNS lookup that the host's
	# network may not answer.
	printf 'ntp=127.0.0.1\n' > "$tmp/plan9.ini"
	SDL_VIDEODRIVER=dummy "$srv" -c "$tmp/plan9.ini" -l "$(dirname "$0")/../rc" \
		-r "$root" -s "$tmp/b.sock" > "$tmp/b.log" 2>&1 &
	bpid=$!
	i=0
	while [ ! -S "$tmp/b.sock" ] && [ $i -lt 500 ]; do i=$((i + 1)); sleep 0.01; done
	printf '%s\n' 'ls /mnt/factotum/ctl; cat /dev/user; echo' 'slay init | rc' |
		"$emu" -s "$tmp/b.sock" -b cpu > "$tmp/out" 2>&1
	kill $bpid
	out=$(grep -v "^$\|^init: starting\|dns resolver\|started on tcp" "$tmp/out")
	[ "$(echo $out)" = "/mnt/factotum/ctl $USER" ] || { echo "$out"; exit 1; }
	;;
boot-ns)
	# After boot, a process from Linux gets the namespace of
	# /lib/namespace: mntgen on /n and /mnt, factotum, cs and dns.
	printf 'ntp=127.0.0.1\n' > "$tmp/plan9.ini"
	SDL_VIDEODRIVER=dummy "$srv" -c "$tmp/plan9.ini" -l "$(dirname "$0")/../rc" \
		-r "$root" -s "$tmp/b.sock" > "$tmp/b.log" 2>&1 &
	bpid=$!
	i=0
	while [ ! -S "$tmp/b.sock" ] && [ $i -lt 500 ]; do i=$((i + 1)); sleep 0.01; done
	mkfifo "$tmp/con"
	"$emu" -s "$tmp/b.sock" -b cpu < "$tmp/con" > "$tmp/out" 2>&1 &
	exec 3> "$tmp/con"
	out=
	i=0
	while [ $i -lt 100 ]; do
		out=$("$emu" -s "$tmp/b.sock" "$bin/rc" -c 'mkdir -p /n/x && ls -d /n/x /mnt/factotum/ctl /net/cs /net/dns /mnt/term' 2>/dev/null | LC_ALL=C sort)
		[ "$(echo $out)" = "/mnt/factotum/ctl /mnt/term /n/x /net/cs /net/dns" ] && break
		i=$((i + 1))
		sleep 0.2
	done
	echo 'slay init | rc' >&3
	exec 3>&-
	kill $bpid
	[ "$(echo $out)" = "/mnt/factotum/ctl /mnt/term /n/x /net/cs /net/dns" ] || { echo "$out"; exit 1; }
	;;
daemon-pipe)
	# A daemon with its output redirected does not keep the host pipe open.
	# If it does, the test hangs until its timeout.
	out=$(run "$bin/rc" -c 'mntgen -s slashmnt /mnt >/dev/null >[2=1]; echo ok')
	[ "$out" = ok ] || { echo "[$out]"; exit 1; }
	;;
plumb)
	# The daemons keep the Plan 9 stdout, as on 9front: write to a file.
	run "$bin/rc" -c 'mntgen -s slashmnt /mnt; echo include basic > /env/rules; plumber -p /env/rules
		cat /mnt/plumb/edit > /env/got & sleep 0.5; plumb /lib/namespace; sleep 0.5; cat /env/got' > "$tmp/out" 2>&1 || exit 1
	out=$(cat "$tmp/out")
	case $(echo $out) in "plumb edit "*" text addr= 14 /lib/namespace") ;; *) echo "$out"; exit 1 ;; esac
	;;
webfs)
	# webfs and hget over devip, from a local listener.
	port=$((20000 + $$ % 20000))
	run "$bin/rc" -c "mntgen -s slashmnt /mnt; webfs
		aux/listen1 -t tcp!127.0.0.1!$port /bin/rc -c 'echo HTTP/1.0 200 OK; echo; echo hello web' &
		sleep 0.5; hget http://127.0.0.1:$port/; kill listen1 | rc" > "$tmp/out" 2>/dev/null || exit 1
	out=$(tail -n 1 "$tmp/out")
	[ "$out" = "hello web" ] || { echo "$out"; exit 1; }
	;;
*)
	echo "unknown case $case_"
	exit 1
	;;
esac
