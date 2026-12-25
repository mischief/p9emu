# AGENTS.md

p9emu runs 9front amd64 a.out binaries on Linux with syscall user
dispatch. See README.md for the build, tests and file layout.

To run p9emu from a script or as an agent tool, read p9emu(1) and
p9emu-server(1) in `man/`: a server of your own, boot services,
windows on Xvfb, and the caveats.

## Plan 9 ABI notes

- A syscall stub puts the number in BP (RARG), stores the first argument
  at 8(SP), and runs SYSCALL. Each argument takes one 8-byte slot. An int
  or long is 32 bits: read only the low half, because the high half can
  hold garbage.
- The result goes in AX. On error the stub returns -1, and the process
  error string holds the message (errstr swaps it with the caller's buffer).
- At entry, AX holds the Tos address and SP points at argc, then argv[].
- Text maps from file offset 0, with the header, at 0x200000. Data starts
  on the next 2 MiB boundary.
- The stack is at P9_STKTOP, below the ASan shadow, not at the 9front
  address.
- References: 9front `sys/src/9/port/sysproc.c` (sysexec),
  `sys/src/9/pc64/trap.c` (execregs), `sys/src/libc/9syscall`.

## Server

- `server/` holds the kernel: copies of drawterm `kern/` files, and
  9front `port/` files built against them. Its `dat.h` and `fns.h` are
  its own. Plan 9 C. Include `u.h` first:
  system headers before it redefine `_XOPEN_SOURCE`. After `lib.h`,
  `long` is `int` and `listen` is `pm_listen`, so socket code lives in
  `lib/sock.c`.
- Do not change files in `third_party/drawterm/`; it builds only the
  libraries now.
- To port a 9front file, replace its copy in `server/`. The kernel
  builds with `-fplan9-extensions` for unnamed struct members. `ulong` is
  32 bits there, but `~0UL` is 64 bits: write `~(ulong)0`.
- `kproc` shares the namespace and fds of the caller. A kernel process
  that a client request starts must close its fd group, or it keeps
  host pipes open. A long-lived one calls `kprocdetach`.
- Each SDL window is a `Term` (screen.h). A `Session`, the processes
  that descend from one p9emu started from Linux, holds its Term, as a
  9front machine has one screen whatever the namespaces. Chans of `#i`,
  `#m` and `#b` keep the Term id in `dev`. Device entry points call
  `useterm`, which sets the per-thread `curterm` that the device state
  macros read.
- `/dev/cons` reads the keyboard of the session's window, as on a bare
  9front screen, until kbdfs opens `#b/kbd`. Without a window it reads
  the server's stdin.
- The `sys*` functions in syscall.c call 9front's syscalls in sysfile.c
  (renamed `ksys*`, with a `va_list`). They put the error in
  `up->syserrstr`, and assert that no error label is set when they start.
- QLock keeps drawterm's layout (`lk`, `hold`, `first`, `last`), because
  the drawterm libraries share it. The code is 9front's qlock.c.

## Rules

- Follow CODING_STYLE.md: KNF, no stdio (`banned.h`), TAP tests.
- Before a commit, `build` and `build-asan` both build with no warnings
  and pass `meson test`. Run ASan tests with `env -u LD_PRELOAD`.
- The SIGSYS handler interrupts only Plan 9 code, so it can call libc.
  Do not add handlers that run Plan 9 code inside the handler.
- fork and exec run inside the SIGSYS handler. Linux clears syscall user
  dispatch on fork: the child calls `p9emu_trap_enable` again. exec does
  not call execve: it unmaps the Plan 9 range, loads the new image, sets
  dispatch for the new text, and edits the ucontext, so the return from
  the handler starts the program.
- SIGINT and SIGALRM can arrive inside the SIGSYS handler: their handler
  must stay async-signal-safe. SIGIO is blocked there; the client reads
  the note socket after each reply.
- After the first RFMEM, data, bss and heap are a MAP_SHARED memfd up to
  the stack, and Linux fork keeps them shared. A fork without RFMEM
  copies them in the parent before fork, so the copy is the memory at
  the fork, not later.
- A fault outside Plan 9 text keeps the default action, so a bug in the
  emulator still dumps core.
