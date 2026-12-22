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
  starts with `P9EMU_WIRE_NOTECTL`: `stop`, `stopsys`, `nice n` or
  `cpu n`. The client sets its host priority or CPU itself. For `stop`,
  it sends STOP (1004) between syscalls, and the server holds the reply
  until `start`. For `stopsys` (from `startsyscall`), it sends STOP at
  its next syscall.
- The client sends `struct p9emu_wire_intr` with the seq of the request
  that a note signal interrupted. If the server still runs that request,
  it sets `notepending` and wakes the process, as 9front's `postnote`
  does.

A request has the flag FNOTE when the client has a note to deliver. The
server then sets `notepending` before it runs the request.
