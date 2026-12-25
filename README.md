# p9emu

Copyright (c) 2026 Nick Owens <mischief@offblast.org>  
ISC License, with MIT-licensed parts from drawterm and 9front — see
[LICENSE](LICENSE)

p9emu runs 9front amd64 and arm64 programs on Linux. It runs the a.out natively
at the addresses that the 9front kernel uses. Each system call goes to
a Plan 9 kernel, and that kernel runs in a Linux process. rc, rio,
acme, mk and the compilers work, and a 9front terminal can boot.

This is a prototype.

## Requirements

- An amd64 or arm64 CPU. p9emu runs the binaries of the host CPU.
- On amd64, Linux 6.17 or later, for `PR_SYS_DISPATCH_INCLUSIVE_ON`.
  With `-Dtrap=seccomp`, or on arm64, any Linux with seccomp filters.
- meson, ninja, a C compiler, and SDL2.
- 7z (p7zip) and a 9front amd64 ISO, to make a root.

## Build

```sh
meson setup build
meson compile -C build
meson install -C build    # optional
```

The default build type is `debugoptimized`: `-O2` with debug
information. Use `--buildtype=debug` for `-O0`. `-Dtests=false` skips
the test suite and the fuzz targets.

The programs are `build/src/p9emu` and `build/server/p9emu-server`.
The commands below use `p9emu`; from the build tree, use
`build/src/p9emu`.

## Make a root from an ISO

p9emu reads the 9front tree from a host directory: the root. The
default root is `~/.local/share/p9emu/root`.

1. Get the latest amd64 ISO from <https://9front.org/iso/> and
   decompress it:

   ```sh
   gunzip 9front-*.amd64.iso.gz
   ```

2. Install the root with `mkroot.sh` from the source tree. The last
   argument is a file in `/adm/timezone`, such as `US_Pacific`, `GMT`
   or `CET`. The default is `US_Eastern`.

   ```sh
   P9EMU=build/src/p9emu P9EMU_SERVER=build/server/p9emu-server \
     ./mkroot.sh 9front-*.amd64.iso ~/.local/share/p9emu/root US_Pacific
   ```

   The root must not exist. mkroot.sh extracts a small bootstrap with
   7z. Then, under p9emu, it does the steps of the 9front installer
   that apply to a directory: `inst/copydist` copies the distribution
   from the ISO, and the zone file becomes `/adm/timezone/local`, as
   `inst/tzsetup` does. The copy takes about 15 seconds and 500 MB.

3. Check the root:

   ```sh
   p9emu rc -c 'echo hello from $sysname; ls /mnt/term'
   ```

Your Plan 9 user name is your Linux user name. The first
`p9emu -b terminal` runs 9front's `newuser`, which makes a profile in
`/usr/$user/lib` that starts rio.

## Run

```sh
p9emu                     # an interactive rc in $home
p9emu rc                  # rc, interactive on a terminal
p9emu -c 'ls /n'          # rc -c, with the arguments as $*
p9emu -b terminal         # boot a terminal: termrc, then rio
p9emu -b cpu              # boot a cpu server: cpurc, then rc
p9emu -k                  # stop the server
```

The full usage:

```
p9emu [-t] [-s socket] [program [arg ...]]
p9emu [-t] [-s socket] -c command [arg ...]
p9emu [-t] [-s socket] -b terminal|cpu [arg ...]
p9emu [-s socket] -k
p9emu-server [-Ae] [-c bootfile] [-l lib] [-r root] [-S srvdir] [-s socket]
```

- `program` is a path in the Plan 9 namespace. As in rc, a name that
  does not start with `/`, `./` or `../` is in `/bin`. Without a
  program, p9emu runs `rc -i` in `$home`.
- `-c` runs `rc -c command`.
- `-b` boots as 9front does for `service=terminal` or `service=cpu`.
- `-t` writes each system call and its result to standard error.
- `-k` stops the server.
- `-c` reads a plan9.ini-style file of `name=value` lines into the
  boot environment, for example `service=cpu` or `nvram=`.
- `-S` names the host directory that mirrors `/srv`: see below.

The first `p9emu` starts the server. The server stops 2 seconds after
its last client exits. Its log is the socket path with `.log`, for
example `$XDG_RUNTIME_DIR/p9emu.sock.log`.

### Files

| Path | Contents |
|---|---|
| `/`, `/root` | the root, as 9front's `/root` |
| `/mnt/term` | the host's `/`, as drawterm |
| `/tmp` | `/usr/$user/tmp` in the root |

Access to host files uses your Linux permissions.

### Windows

The processes that come from one `p9emu` command are a session. A
session gets one SDL window when a process first opens `#i` (draw),
`#m` (mouse) or `#b` (keyboard), as a 9front machine has one screen.

- `p9emu -b terminal` opens a window with rio. Programs in rio draw in
  rio.
- A program that you run alone draws in its own window, and reads the
  keys of that window from `/dev/cons`. If the server has a display
  (`DISPLAY`, `WAYLAND_DISPLAY` or `SDL_VIDEODRIVER`), it binds `#i` and
  `#m` in `/dev` at boot, as 9front's screenrc does, so
  `p9emu games/catclock` opens a window. The window opens when a
  program opens a file of `#i` or `#m`, not at the bind. With the
  devices bound by hand:

  ```sh
  p9emu rc -c "bind -a '#i' /dev; bind -a '#m' /dev; bind -a '#b' /dev; exec acme"
  ```

- To start a program in a running rio, write to rio's `wctl`. rio
  posts its file server as `/srv/rio.$user.$pid`:

  ```
  % mount -b /srv/rio.$user.123 /tmp none
  % echo new -r 100 100 600 400 games/catclock >> /tmp/wctl
  ```

Set `SDL_VIDEODRIVER` to choose the SDL driver, such as `dummy` for no
window.

### /srv on the host

The server makes a unix socket for each service in `/srv`, with the
same name, in a directory next to its socket: for example
`$XDG_RUNTIME_DIR/p9emu.sock.srv`. `-S dir` or `P9EMU_SRVDIR` names
another directory, and an empty name turns the mirror off. Each share
of `#σ` gets a socket in the directory with `.shr` in place of `.srv`.
A connection to a socket speaks 9P2000, and the server serves it
itself: an attach mounts the service, as `mount` does.

```sh
p9emu rc -c 'ramfs -S ram'
NAMESPACE=$XDG_RUNTIME_DIR/p9emu.sock.srv 9p ls ram        # plan9port
9pfuse $XDG_RUNTIME_DIR/p9emu.sock.srv/ram /mnt/ram
mount -t 9p -o trans=unix,version=9p2000 $XDG_RUNTIME_DIR/p9emu.sock.srv/ram /mnt/ram
```

- Use a directory for p9emu alone. A post replaces a socket of the same
  name, so plan9port's namespace directory is not a good choice.
- The server makes the directory with mode 0700 if it is missing.
  Each socket has mode 0600. A client gets the
  service as the server's user, without Plan 9 authentication.
- A service that does not speak 9P gives an error, or waits as `mount`
  of it does.
- `p9emu -k`, SIGTERM and SIGINT remove the sockets. A server that is
  killed with SIGKILL leaves them: they refuse connections.

### Notes and stopping

- Del in a rio window sends the note `interrupt`, as on 9front.
- ^C in the Linux terminal sends `interrupt` to the foreground note
  group. `rfork(RFNOTEG)` makes a new Linux process group.
- ^C in the terminal of `p9emu -b` stops all processes of the session.
- If you close the window, all processes of its session stop.

### Environment

| Variable | Use | Default |
|---|---|---|
| `P9EMU_ROOT` | the root | `$XDG_DATA_HOME/p9emu/root`, or `~/.local/share/p9emu/root` |
| `P9EMU_SOCK` | the server socket | `$XDG_RUNTIME_DIR/p9emu.sock`, or `/tmp/p9emu-UID/p9emu.sock` |
| `P9EMU_SERVER` | the server program | `p9emu-server` next to `p9emu`, or in the build tree |
| `P9EMU_SRVDIR` | the server mirrors `/srv` here, as `-S`; empty for none | the socket path with `.srv` |
| `P9EMU_SDLDEBUG` | the server logs the events of its windows | off |

One server runs for each socket. Each server has its own namespace,
`/srv` and processes.

## How it works

Each system call from the Plan 9 address range raises SIGSYS in the
client, `p9emu`. On amd64, Linux syscall user dispatch does this. On
arm64, which has no syscall user dispatch, a seccomp filter on the pc
does it. The meson option `trap` (`sud` or `seccomp`) picks one. The client runs some calls
itself. It sends the others to `p9emu-server`, which runs the Plan 9
kernel file code on host threads: chan.c, pgrp.c, sysfile.c, devmnt.c,
devdraw and others. This code started from drawterm, and most of it
is now 9front's. One client connection is one Plan 9 process. See
[docs/design.md](docs/design.md) and [docs/wire.md](docs/wire.md).

- `rfork(RFPROC)` forks the Linux process. The child gets its own
  connection.
- `rfork(RFMEM)` shares data, bss and heap through a memfd, so
  libthread programs run.
- `exec` finds the file in the namespace. The client loads the new
  image in the same Linux process.
- Notes work as on 9front: `notify`, `noted`, `alarm`, and the notes
  that the kernel posts. A fault in Plan 9 code is a `sys: trap` note.
- `rendezvous` goes through the server. `semacquire` and `semrelease`
  use Linux futexes.

The server has these devices:

| Device | Contents |
|---|---|
| `#U` | host files |
| `#c`, `#e`, `#s`, `#d`, `#p`, `#\|` | cons, env, srv, dup, proc, pipe |
| `#I`, `#a` | host sockets, and host interfaces in `ipifc`; TLS |
| `#¤` | capabilities, so that a server can change user |
| `#M`, `#L` | mount driver; host fds |
| `#i`, `#m`, `#b` | draw, mouse and keyboard, on an SDL2 window |
| `#A` | audio, on SDL2 audio; absent without a host audio device |
| `#σ` | shares: unions of mounts that every namespace sees, at `/shr` |
| `#S` | empty |

The server posts the root as `/srv/boot`, so `auth/newns` makes the
namespace from 9front's `/lib/namespace`. `p9emuboot` does the last
part of 9front's bootrc: it starts factotum, and kbdfs for a terminal,
then runs `init`. An announce on all addresses listens on loopback
only, unless the server runs with `-A`.

A server whose boot file sets `bootargs=tls` or `bootargs=tcp` is
diskless, as on 9front. Its root holds only the boot tree, which
`mkroot.sh -b iso dir` installs. `p9emuboot` mounts the root from
`$fs`, over TLS on port 17020 or 9P on port 564, and puts it in place
of the boot tree. Then it writes `bootns` to its `/proc/$pid/ctl`, so
that programs started later from Linux get the same namespace. A cpu
server reads its hostowner key from the
`$nvram` file, so it can make its own tickets before the auth server
runs.

## Development

The `run-*` tests need a root, and skip without one:

```sh
meson setup build -Dp9root=$HOME/.local/share/p9emu/root
meson test -C build
```

ASan and UBSan:

```sh
meson setup build-asan \
  -Db_sanitize=address,undefined \
  -Db_lundef=false \
  -Ddefault_library=static \
  -Dc_link_args='-static-libasan'
meson test -C build-asan
```

`./coverage.sh` writes a coverage report. `./fuzz.sh aout` runs AFL++
on the a.out header parser.

### Layout

| File | Contents |
|---|---|
| `lib/aout.c` | a.out header parse and segment layout, as sysexec does it |
| `lib/load.c` | map text, data and bss; build the stack with Tos and argv |
| `lib/trap.c` | SIGSYS handler, jump to the entry point |
| `lib/trap-sud.c`, `lib/trap-seccomp.c` | the two ways to trap Plan 9 syscalls |
| `lib/arch-amd64.c`, `lib/arch-arm64.c` | registers, Ureg, FPU state and the entry jump for each CPU |
| `lib/sys.c` | syscall table; local handlers and calls to the server |
| `lib/remote.c`, `lib/sock.c` | connection to the server |
| `lib/wire.h`, `lib/p9sys.h` | message format; Plan 9 syscall numbers and flags |
| `src/main.c` | client command line |
| `server/` | the kernel, the boot namespace, one thread for each connection |
| `rc/bin/p9emuboot` | the end of 9front's bootrc |
| `mkroot.sh` | install a root from a 9front ISO |
| `third_party/drawterm/` | unchanged drawterm, for libc, libsec, libdraw and libip (MIT) |
