libp9emu = static_library('p9emu',
  files('arch-' + p9_cputype + '.c', 'trap-' + p9_trap + '.c', 'aout.c', 'exec.c', 'hostproc.c', 'load.c', 'mem.c', 'note.c', 'remote.c', 'sock.c', 'profile.c', 'sys.c', 'sysfmt.c', 'title.c', 'trap.c') + files(p9_compat),
  include_directories: p9emu_inc,
  c_args: p9_guest_args,
)

libp9emu_dep = declare_dependency(
  link_with: libp9emu,
  include_directories: p9emu_inc,
)
