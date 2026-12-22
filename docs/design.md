# p9emu server design

Status: stage 1 works, with RFMEM. docs/wire.md describes notes.
All file syscalls go to the server; there is no fast path yet.

## Goal

Run 9front amd64 binaries on Linux with Plan 9 semantics where possible.
The namespace is the main one. A process can mount a file over
`/bin/x`, then fork and exec a child. The child inherits the namespace,
and sees the mounted file, not the file below it.

Host paths are not a namespace. So every name lookup must go through one
place that holds the per-process namespaces: the server.

## Processes

- **Client**: one Linux process for each Plan 9 process. It holds the
  loaded a.out, its memory, and the SIGSYS handler. User code runs
  natively, as now.
- **Server**: one Linux process for each p9emu instance, like wineserver.
  It holds what Plan 9 processes share: process groups (Pgrp, Fgrp,
  Egrp, Rgrp), chans, mounts, devices, notes, and wait records. Clients
  find it by a socket path. The first client starts it if no server
  is running.

The server holds the kernel in `server/`. It started from drawterm's
`kern/`, which runs the Plan 9 kernel on POSIX threads with `up` from
thread-local storage, and devfs-posix.c for host files. Files move to
their 9front port/ versions one at a time: chan, pgrp, dev, devmnt,
sysfile, qlock, qio, allocb, devpipe, devenv, devdraw, devsrv, devshr and devdup are
9front's now. The mount cache (cache.c) is a stub. A full /sys/src build checks each step.

Each Plan 9 process has one server thread. The client sends a syscall
to it, and the thread runs the kernel code with `up` set to that
process. A syscall that blocks (a pipe read, a 9p reply, `await`)
blocks only that thread. `postnote` interrupts a blocked syscall the
same way the 9front kernel does.

## What goes where

**Server**: each syscall that looks up a name, or changes the
namespace or the fd table:

- `open`, `create`, `stat`, `wstat`, `remove`, `chdir`, `fd2path`
- `bind`, `mount`, `unmount`, `fversion`, `fauth`
- `exec`: the namespace resolves the binary
- `rfork`, `dup`, `close`, `pipe`
- `await`, `notify`, `noted`, `rendezvous`, `alarm`, `sleep`
- reads of a directory, so that union directories merge

**Client**: `brk_`, segments, `errstr`, `exits` (with a message to the
server), and the semaphores (`semacquire`, `semrelease`). A semaphore is
a word in process memory, so a futex can do it, also on memory that
`RFMEM` shares.

**Either**: `pread`, `pwrite` and `seek` on an open fd. See the fast path.

## Staged plan

1. Every file syscall goes to the server, with reads and writes. The
   semantics come first. The tests are rc, bind, mount, rfork and exec.
2. Fast path: if a chan is a host file (devfs), the server passes a host
   fd with `SCM_RIGHTS`. The client then does `pread`, `pwrite` and `seek`
   with no IPC.

The fast path keeps Plan 9 semantics. A mount changes how names resolve,
and does not change an open chan: I/O on a chan always goes to the
device that opened it. So I/O on an open host file can skip the server.

## Process creation

- `rfork(RFPROC)`: the client forks. The child connects to the server and
  names its parent and the rfork flags. The server then shares or copies
  the groups as `sysrfork` does (RFNAMEG, RFCNAMEG, RFFDG, RFCFDG, RFENVG,
  RFCENVG, RFREND, RFNOTEG, RFNOWAIT).
- `RFMEM`: data and bss are on a shared memfd in both processes. The
  stack stays private, as in Plan 9. The loader must map data and bss
  from a memfd from the start, so that a later `RFMEM` can share them.
- `exec`: the server resolves the name, checks the header, and returns a
  host fd for the binary. If the binary is not a host file (for example,
  on a 9p mount), the server sends its bytes and the client loads them
  into anonymous memory. The Pgrp does not change. The client does not
  call execve: it replaces the Plan 9 memory in the same Linux process.

## Boot

The server binds the root tree on `/` and the kernel devices on their
usual names. This is the namespace of a process started from Linux. It
also serves the root tree as `/srv/boot`, with drawterm's exportfs in a
kernel process. So Plan 9's `newns` (libauth) can build the namespace
from `/lib/namespace`, and `init` can run `termrc` or `cpurc`.

The screen is drawterm's devdraw, devmouse and devkbd on an SDL2 window.
One kernel process owns SDL. Other threads mark the changed part of the
screen, or send it a request as an SDL user event. `#b/kbd` gives key
events, as 9front's `#b`, so 9front's kbdfs makes `/dev/kbd` and
`/dev/cons` for rio.

`#A` is 9front's audio device on SDL2 audio. Each session has its own,
as each machine has one card: one reader and one writer at a time, and
the host mixes the sessions. A write returns when at most `delay`
samples are queued, as 9front's hda driver does. `master` scales the
samples. A server without a host audio device has no `#A`, so in a cpu
session from drawterm, `/dev/audio` is drawterm's from `/mnt/term/dev`.

devsrv and devshr tell srvmirror when a service in the root `/srv`, or
a share, comes, goes or gets a new name. srvmirror keeps a host stream
socket for each. One loop thread accepts the connections, reads the
T-messages and writes the replies, with epoll. It is a kernel process,
so that it can start more. A pool of kernel processes runs the
requests on chans, because a chan operation can sleep until another
process answers, as in devmnt. A worker that a flush or a hangup stops
gets the note interrupt. A `/srv` entry is one 9P connection, so a
byte relay would mix the sessions of two host clients: each attach
mounts the service, and the mount driver gives each its own fids and
tags.

The root file tree is a host directory with the 9front layout, for
example a copy of the 9front ISO or a directory such as
`~/.local/share/p9emu/root`.

## Protocol

A message for each syscall: number, Plan 9 pid, and arguments. The client
knows each syscall's signature, so it copies in the data the server needs
(names, write buffers, stat buffers). The reply carries the result, the
error string, and the out data (read buffers, stat results). The server
does not read client memory.

`process_vm_readv` would remove the copies for large I/O, but Yama
`ptrace_scope=1` allows it only after the client calls
`prctl(PR_SET_PTRACER, server_pid)`. Copies are simpler; measure first.

Large reads and writes can use a shared buffer for each process later.

## Open questions

1. **Fd numbers.** It is simplest if a Plan 9 fd is equal to the host fd
   number. A server chan then needs a placeholder host fd in the client,
   and the client must know which fds are local and which are remote.
   If processes share an fd table (rfork without RFFDG),
   `clone(CLONE_FILES)` without `CLONE_VM` shares the host fds. The
   local/remote list must then be shared too, for example in a shared
   page.
2. **Notes.** A note for a client that runs user code: the server sends a
   real signal, and the client handler builds the note frame. A note for
   a client blocked in a server syscall: the server interrupts the
   syscall, and the reply carries the note.
3. **pids.** Plan 9 pids come from the server. The Linux pid is only for
   signals. `Tos.pid` holds the Plan 9 pid.
4. **Many instances.** One server is one "machine". Two servers with two
   socket paths are two machines, as with two Wine prefixes.
5. **Kernel source.** The kernel started from drawterm `kern/`, which
   has the host-thread layer and devfs. It moves to 9front `port/`
   file by file.
