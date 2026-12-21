#!/bin/sh
# mkroot.sh ISO ROOT [TIMEZONE]: install 9front from ISO into the host
# directory ROOT. 7z extracts a small bootstrap. Then, under p9emu, the
# installer's inst/copydist copies the distribution, and the zone file
# becomes /adm/timezone/local, as inst/tzsetup does (default US_Eastern).
# With -b, ROOT gets only the boot tree of 9front's kernel (bootfs.proto
# and factotum), for a server that boots its root from a file server.
set -eu

boot=
[ "${1:-}" = -b ] && { boot=1; shift; }
[ $# -ge 2 ] || { echo "usage: $0 [-b] iso root [timezone]" >&2; exit 2; }
iso=$(realpath "$1")
root=$2
tz=${3:-US_Eastern}
here=$(dirname "$(realpath "$0")")
emu=${P9EMU:-p9emu}
srv=${P9EMU_SERVER:-p9emu-server}

[ -e "$root" ] && { echo "$root exists" >&2; exit 1; }
mkdir -p "$root"
root=$(realpath "$root")
tmp=$(mktemp -d)
spid=
trap 'kill $spid 2>/dev/null; rm -rf "$tmp"' EXIT

# The bootstrap: the commands that the copy runs.
7z x -o"$tmp/boot" "$iso" amd64/bin rc lib/namespace sys/lib/sysconfig/proto adm/timezone >/dev/null
mkdir -p "$tmp/boot/n" "$tmp/boot/tmp" "$tmp/boot/usr"

SDL_VIDEODRIVER=dummy "$srv" -l "$here/rc" -r "$tmp/boot" -s "$tmp/sock" >"$tmp/server.log" 2>&1 &
spid=$!
i=0
while [ ! -S "$tmp/sock" ]; do
	i=$((i + 1))
	[ $i -gt 500 ] && { cat "$tmp/server.log" >&2; exit 1; }
	sleep 0.01
done

if [ -n "$boot" ]; then
	# Lines with a source file are bootrc's own scripts; p9emuboot does their work.
	"$emu" -s "$tmp/sock" "$tmp/boot/amd64/bin/rc" -c "
		mntgen -s slashn /n
		9660srv
		mount /srv/9660 /n/dist /mnt/term$iso || exit mount
		bind -c /mnt/term$root /n/newfs || exit bind
		awk '/ /{next} {print} /^		auth\$/{print \"			factotum\"}' \\
			/n/dist/sys/src/9/boot/bootfs.proto >/tmp/boot.proto
		disk/mkfs -z 16372 -s /n/dist -d /n/newfs /tmp/boot.proto
	"
	mkdir -p "$root/usr"
	echo "installed the 9front boot tree in $root"
	exit 0
fi

"$emu" -s "$tmp/sock" "$tmp/boot/amd64/bin/rc" -c "
	mntgen -s slashn /n
	9660srv
	mount /srv/9660 /n/dist /mnt/term$iso || exit mount
	bind -c /mnt/term$root /n/newfs || exit bind
	/rc/bin/inst/copydist go || exit copydist
	cp /n/newfs/adm/timezone/$tz /n/newfs/adm/timezone/local
"
# newns reads this: the host's files in /mnt/term, as drawterm has them.
printf '%s\n' "bind '#U' /mnt/term" >> "$root/lib/namespace.local"
echo "installed 9front in $root"
