# p9emu

Copyright (c) 2026 Nick Owens <mischief@offblast.org>  
ISC License — see [LICENSE](LICENSE)

Run 9front amd64 binaries on Linux. p9emu maps the a.out at the
addresses the 9front kernel uses and runs it natively. Linux syscall user
dispatch (`PR_SYS_DISPATCH_INCLUSIVE_ON`, Linux 6.17 or later) sends each
syscall from the Plan 9 text to a SIGSYS handler, which does the call
with Linux syscalls.

This is a prototype. Plan 9 fds are host fds, and names are host paths.
There is no namespace, no `rfork(RFPROC)`, no notes, and no directory
reads. Filters such as cat, wc, sed, grep, tr, sort, awk and sha1sum work.

```sh
p9emu [-t] binary [arg ...]
```

`-t` writes each syscall and its result to standard error.

## Build

```sh
meson setup build -Dp9bin=/path/to/9front/amd64/bin
meson compile -C build
meson test -C build
```

The `run-*` tests need 9front `cat` and `echo` in the `p9bin` directory,
and skip without them. To get them from a 9front ISO:

```sh
isoinfo -i 9front.amd64.iso -x /AMD64/BIN/CAT > cat
```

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
| `lib/sys.c` | syscall table and handlers |
| `lib/dir.c` | pack a Dir in the form stat(2) returns |
| `src/main.c` | command line |
