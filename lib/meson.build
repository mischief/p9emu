libp9emu = static_library('p9emu',
  files('aout.c', 'exec.c', 'load.c', 'mem.c', 'note.c', 'remote.c', 'sock.c', 'sys.c', 'title.c', 'trap.c'),
  include_directories: p9emu_inc,
)

libp9emu_dep = declare_dependency(
  link_with: libp9emu,
  include_directories: p9emu_inc,
)
