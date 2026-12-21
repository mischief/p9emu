# p9emu

Copyright (c) 2026 Nick Owens <mischief@offblast.org>  
ISC License — see [LICENSE](LICENSE)

Run 9front amd64 binaries on Linux. p9emu maps the a.out at the
addresses the 9front kernel uses and runs it natively. Linux syscall user
dispatch (`PR_SYS_DISPATCH_INCLUSIVE_ON`, Linux 6.17 or later) sends each
syscall from the Plan 9 text to a SIGSYS handler.

Syscalls on names, fds and the namespace go to `p9emu-server`, which runs
the Plan 9 kernel file code (chan.c, pgrp.c, sysfile.c, devmnt.c and
others) on host threads. It started from drawterm's copy, and parts are
now 9front's. One client connection is one Plan 9
process. See [docs/design.md](docs/design.md) and
[docs/wire.md](docs/wire.md).

`rfork(RFPROC)` forks the Linux process and gives the child its own
connection. `exec` resolves the name in the namespace; the client maps
the new image in the same Linux process and keeps its connection. rc runs commands,
pipelines and `#!` scripts, and a bind is seen by the children that
inherit the namespace.

Each process has an environment group, shared or copied by `rfork` as
in 9front. A process started from Linux gets a copy of the boot
environment: `user`, `sysname`, `cputype`, `objtype`, `service`,
`rootdir`, and `timezone` from `/adm/timezone/local`.

Notes work as in 9front: `notify`, `noted`, `alarm`, and the notes the
server posts, such as `sys: write on closed pipe`. SIGINT is the note
`interrupt`, and a fault in Plan 9 code is a `sys: trap` note. A wait
message names the process, as in 9front.

The server has these devices: `#U` (host files), `#c`, `#e`, `#|`,
`#I` (host sockets), `#a` (TLS), `#M`, `#L` (host fds), `#s` (`/srv`),
`#d` (`/fd`), `#p` (`/proc`), an empty `#S`, and `#i` (draw), `#m`
(mouse) and `#b` (keyboard) on an SDL2 window. `#s` and `#d` come from 9front. `#p`
has `args`, `ctl` (`kill`), `fd`, `note`, `notepg`, `noteid`, `ns` and
`status`, so `ps`, `kill`, `slay` and `ns` work.

The server posts the root tree as `/srv/boot`, a 9P server, so
`auth/newns` builds the namespace from 9front's `/lib/namespace`.
`p9emuboot` does the last part of 9front's bootrc: it starts factotum,
and for a terminal kbdfs, then runs `init`, which runs `cpurc` or
`termrc`. A new user gets 9front's `newuser` profile, which starts rio. `cpurc` starts
`mntgen`, `cs`, `dns` and `listen`. Under `rc`, `webfs` and `hget` fetch http and https URLs,
and the `plumber` works. An announce on all addresses listens on
loopback only, unless the server runs with `-A`.

`rfork(RFMEM)` shares data, bss and heap through a memfd, so libthread
programs run. `rendezvous` goes through the server, and `semacquire`
and `semrelease` use Linux futexes.

This is a prototype.

```sh
p9emu [-t] [-s socket] program [arg ...]
p9emu [-t] [-s socket] -b terminal|cpu [arg ...]
p9emu [-s socket] -k
p9emu-server [-Ae] [-l lib] [-r root] [-s socket]
```

If no server listens, `p9emu` starts one with `-e`, which makes the
server exit two seconds after its last client is gone. Its log is the
socket path with `.log`. `p9emu -k` stops the server. One server runs
for each socket.

`root` is a host directory with a 9front tree (default `$P9EMU_ROOT`,
`$XDG_DATA_HOME/p9emu/root`, or `~/.local/share/p9emu/root`); the server
binds it on `/` and `/root`, as 9front does, and the host root on
`/mnt/term`, as drawterm does. `lib/bin`, with
`p9emuboot`, goes after `/bin` (default the installed `share/p9emu`, or
the source tree's `rc` for a server in the build tree). The socket is
`$P9EMU_SOCK`, `$XDG_RUNTIME_DIR/p9emu.sock`, or
`/tmp/p9emu-UID/p9emu.sock`. `$P9EMU_SERVER` names the server binary;
by default it is next to `p9emu`, or in the build tree.

`program` is a path in the server's namespace: a name without a slash
is in `/bin`, as `p9emu rc`. A host path works too. `-t` writes each
syscall and its result to standard error.

## Build

```sh
meson setup build -Dp9root=$HOME/.local/share/p9emu/root
meson compile -C build
meson test -C build
```

To boot 9front's `cpurc` and get an `rc` prompt, or `termrc` and a
terminal with rio, as 9front's `service` does:

```sh
p9emu -b cpu
p9emu -b terminal
```

Each `p9emu` started from Linux, with all the processes that descend
from it, gets one window when it first attaches `#i`, `#m` or `#b`. So
`p9emu -b terminal` and a second `p9emu -b terminal` open two windows,
and programs in rio draw in rio. Closing the window ends every process
of that session, as a 9front machine powers off. In the terminal that
runs `p9emu -b`, ^C does the same; the console is the window. Otherwise
^C is the note `interrupt` for the foreground note group: a process
that makes a new note group with `rfork(RFNOTEG)` gets a new Linux
process group. Del in a rio window sends `interrupt`, as on 9front.
Until then the server needs no display. Set `SDL_VIDEODRIVER` to choose the SDL driver, such
as `dummy` for no window.

The `run-*` tests need a 9front root in `p9root`, and skip without one.
`mkroot.sh` installs one from a 9front ISO as 9front's installer does:
9front's 9660srv and `disk/mkfs` copy the whole distribution with
`allproto`. It needs 7z for a small bootstrap.

```sh
P9EMU=build/src/p9emu P9EMU_SERVER=build/server/p9emu-server \
  ./mkroot.sh 9front.amd64.iso ~/.local/share/p9emu/root US_Pacific
```

As on 9front, `#/` has the mount points and the root tree goes after
it, and `/tmp` is the user's `/usr/$user/tmp`.

ASan + UBSan:

```sh
meson setup build-asan \
  -Db_sanitize=address,undefined \
  -Db_lundef=false \
  -Ddefault_library=static \
  -Dc_link_args='-static-libasan'
meson test -C build-asan
```

`./coverage.sh` writes a coverage report, and `./fuzz.sh aout` runs AFL++
on the a.out header parser.

## Layout

| File | Contents |
|---|---|
| `lib/aout.c` | a.out header parse and segment layout, as sysexec does it |
| `lib/load.c` | map text, data and bss; build the stack with Tos and argv |
| `lib/trap.c` | SIGSYS handler, syscall user dispatch, jump to the entry point |
| `lib/sys.c` | syscall table; local handlers and calls to the server |
| `lib/remote.c`, `lib/sock.c` | connection to the server |
| `lib/wire.h`, `lib/p9sys.h` | message format; Plan 9 syscall numbers and flags |
| `src/main.c` | client command line |
| `server/` | server: the kernel, boot namespace, one thread for each connection |
| `third_party/drawterm/` | unchanged drawterm, for libc, libsec, libdraw and libip (MIT) |
