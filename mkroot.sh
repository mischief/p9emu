#!/bin/sh
# mkroot.sh ISO ROOT [TIMEZONE]: install 9front from ISO into the host
# directory ROOT, as 9front's installer copies it. 7z extracts a small
# bootstrap; then 9front's 9660srv and disk/mkfs, under p9emu, copy the
# whole distribution with allproto. TIMEZONE names a file in
# /adm/timezone (default US_Eastern, as the installer).
set -eu

[ $# -ge 2 ] || { echo "usage: $0 iso root [timezone]" >&2; exit 2; }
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

"$emu" -s "$tmp/sock" "$tmp/boot/amd64/bin/rc" -c "
	mntgen -s slashn /n
	9660srv
	mount /srv/9660 /n/dist /mnt/term$iso || exit mount
	bind -c /mnt/term$root /n/newfs || exit bind
	disk/mkfs -z 16372 -s /n/dist -d /n/newfs /sys/lib/sysconfig/proto/allproto
	cp /n/newfs/adm/timezone/$tz /n/newfs/adm/timezone/local
"""
# newns reads this: the host's files in /mnt/term, as drawterm has them.
printf '%s\n' "bind '#U' /mnt/term" >> "$root/lib/namespace.local"
echo "installed 9front in $root"
