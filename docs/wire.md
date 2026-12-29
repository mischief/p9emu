# Wire format

Each Plan 9 syscall that goes to the server is one `p9emu_wire_req` and
one `p9emu_wire_rep` (see `lib/wire.h`). `nr` is the Plan 9 syscall number.
"data" is the request data. "reply" is the reply data. Strings in the data
end with NUL. An int argument is sign-extended to 64 bits.

The reply flag `P9EMU_WIRE_RNOTE` says that the server sent notes on the
note socket since the last reply. The client reads the note socket only
then. A note that comes later raises SIGIO.

The reply flag `P9EMU_WIRE_RARGS` says that a write to `/proc/n/args`
renamed the process. The client then sends ARGS (1003), with no
arguments; the reply is the new name, and the client puts it in its host
process title.

| syscall | arguments and data |
|---|---|
| open | a0 mode; data name |
| create | a0 mode, a1 perm; data name |
| close | a0 fd |
| dup | a0 oldfd, a1 newfd |
| pread | a0 fd, a1 count, a2 offset; reply bytes |
| pwrite | a0 fd, a1 offset; data bytes |
| seek | a0 fd, a1 offset, a2 type; ret is the new offset |
| stat | a0 count; data name; reply stat |
| fstat | a0 fd, a1 count; reply stat |
| wstat | data name, then stat |
| fwstat | a0 fd; data stat |
| chdir | data name |
| remove | data name |
| fd2path | a0 fd, a1 count; reply path with NUL |
| bind | a0 flag; data name, old |
| mount | a0 fd, a1 afd, a2 flag; data old, aname |
| unmount | a0 1 if there is a name; data name, old |
| pipe | reply two int32 fds |
| rfork | a0 flags, without RFPROC |
| exec | data name; reply fd (SCM_RIGHTS): a memfd with the file. Changes nothing |
| execcommit | data name; closes the OCEXEC fds and names the process |
| notefd | request fd: the client's end of its note socket |
| rfork | a0 flags with RFPROC; ret child pid; reply fd: the child's connection |
| exits | data status; the server keeps it for the wait message |
| await | a0 count; reply wait message, as await(2) |

HELLO (1000) is the first message on a connection from `p9emu`. It
carries fds 0, 1 and 2 with SCM_RIGHTS. Its ret is the Plan 9 pid.
A connection that a parent got from rfork has no HELLO.

## Notes

Each process has a note socket, a SOCK_SEQPACKET pair. The client sends
its end with NOTEFD (1002) after HELLO, and a fork child sends a new one
before it runs. On the socket:

- The server sends a note as a string, from `postnote`. The client gets
  SIGIO, or reads the socket after its next reply.
- The server sends a ctl message from `/proc/n/ctl` as a string that
  starts with `P9EMU_WIRE_NOTECTL`: `stop`, `stopsys`, `stopnote`,
  `profile`, `nice n` or `cpu n`. The client sets its host priority or CPU itself.
  For `stop`, it sends STOP (1004) between syscalls, and the server
  holds the reply until `start`. For `stopsys` (from `startsyscall`), it
  sends STOP at its next syscall. For `stopnote` (from `startstop`), it
  sends STOP before it delivers its next note.
- The client sends `struct p9emu_wire_intr` with the seq of the request
  that a note signal interrupted. If the server still runs that request,
  it sets `notepending` and wakes the process, as 9front's `postnote`
  does.
- For a read of `/proc/n/note`, the server sends a
  `p9emu_wire_notepop` with an id. The client pops the oldest queued note
  and replies with a `p9emu_wire_noterep`, or len 0 when the queue is
  empty. A Broken process has no client and returns 0 without a query.

## Debugging

acid reads `/proc/n/text`, `segment`, `mem`, `regs` and `fpregs`.

- NOTEFD, and HOSTPID (1005) from a fork child, give the Linux pid in
  a[0]. The server reads and writes Plan 9 memory through
  `/proc/<pid>/mem`. The client lets it with `PR_SET_PTRACER`, for Yama.
- At each syscall the client copies its registers, as a Ureg, to an
  address in its own memory: a[1] of NOTEFD and HOSTPID, with the size
  in a[2]. `/proc/n/regs` of a process that is not stopped reads them,
  as 9front reads `dbgreg`.
- STOP carries the Ureg, then the FP state in the layout of 9front's
  FPsave: a[0] and a[1] are their sizes. `regs` and `fpregs` of a
  stopped process are this copy. If a debugger wrote them, ret has bit
  1 set and the reply has the new copy, and the client loads it.
- A STOP for `startsyscall` also carries the text of
  `/proc/n/syscall`, after the FP state, in 9front's syscallfmt or
  sysretfmt format: a[2] is its size. a[3] is 1 at the syscall and 0 at
  its return; at the syscall the server adds the pid and the name in
  front. If the debugger restarts the process with `startsyscall`, ret
  has bit 2 set, and the client stops again at the next syscall or
  return.
- `ctl profile` sends `profile`. The client counts a tick each 1 ms of
  CPU time (`ITIMER_PROF`) in 32-bit counts, one for each 8 bytes of
  text, with the count of all ticks first, as 9front's segclock. a[3] of
  NOTEFD and HOSTPID is the address of two 64-bit words in the client:
  the address of the counts and their size in bytes, or 0. The server
  reads `/proc/n/profile` from there. A fork child keeps the counts;
  exec drops them.
- `/proc/n/wait` takes the next wait message of the process, and `proc`
  gives the bytes of the server's Proc, as 9front gives its own.
- BROKEN (1006) has the data of STOP. A fault with no note handler
  sends it after EXITS, as 9front's pexit makes the process Broken. The
  server sends the wait message and closes the files and namespace. The
  process stays in `/proc` for acid until `kill` or until four newer
  processes break. Then the reply comes and the client exits.
- PWRITEMEM (1007) is a pwrite of 16 KB or more: a[0] fd, a[1] offset,
  a[2] the address of the data in the client and a[3] the count, at
  most 16 MB. The server reads the data with `process_vm_readv`, so it
  does not go through the socket. If the server cannot read the client,
  the error is `p9emu: cannot read client memory`, and the client then
  sends its writes on the socket.
- `/proc/n/text` opens the image that exec read, and `segment` lists the
  stack, text, data and bss of the a.out header and the Linux maps.

A request has the flag FNOTE when the client has a note to deliver. The
server then sets `notepending` before it runs the request.
