# Wire format

Each Plan 9 syscall that goes to the server is one `p9emu_wire_req` and
one `p9emu_wire_rep` (see `lib/wire.h`). `nr` is the Plan 9 syscall number.
"data" is the request data. "reply" is the reply data. Strings in the data
end with NUL. An int argument is sign-extended to 64 bits.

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
