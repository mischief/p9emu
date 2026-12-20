# The server's own files use drawterm's headers, so the project's strict
# warnings do not apply. Undeclared functions are still errors: drawterm
# returns pointers, which an implicit int declaration truncates.
srv_args = ['-DPTHREAD', '-D_THREAD_SAFE', '-D_REENTRANT', '-fno-sanitize-trap=all',
  '-Werror=implicit-function-declaration', '-Werror=int-conversion',
  '-Wno-missing-braces', '-Wno-parentheses', '-Wno-sign-conversion']
srv_opts = ['c_std=gnu11', 'warning_level=1', 'werror=true']

# devfs.c is a changed drawterm file: it builds with drawterm's flags.
dt_kern = static_library('dtkern', dt_kern_src, 'devenv.c', 'devfs.c', 'devlfd.c', 'devsrv.c', 'devdup.c', 'stub.c',
  include_directories: dt_inc,
  c_args: dt_args,
  override_options: dt_opts,
)

p9emu_server = executable('p9emu-server', 'main.c', 'conn.c', 'devproc.c', 'devtab.c', 'host.c', 'note.c', 'proc.c',
  include_directories: [p9emu_inc, dt_inc],
  c_args: srv_args,
  override_options: srv_opts,
  link_with: [dt_kern, dt_libip, dt_libc, libp9emu],
  dependencies: [dependency('threads')],
  install: true,
)
