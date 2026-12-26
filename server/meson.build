# The server's own files use drawterm's headers, so the project's strict
# warnings do not apply. Undeclared functions are still errors: drawterm
# returns pointers, which an implicit int declaration truncates.
srv_args = ['-DPTHREAD', '-D_THREAD_SAFE', '-D_REENTRANT',
  '-fplan9-extensions',
  '-Werror=implicit-function-declaration', '-Werror=int-conversion',
  '-Wno-missing-braces', '-Wno-parentheses', '-Wno-sign-conversion'] + no_sanitize_trap
srv_opts = ['c_std=gnu11', 'warning_level=1', 'werror=true']

# The kernel: copies of drawterm and 9front files, with drawterm's flags.
dt_kern = static_library('dtkern', dt_kern_src,
  'alloc.c', 'allocb.c', 'tas.c', 'bootmnt.c', 'cache.c', 'chan.c', 'data.c', 'dev.c', 'devcons.c',
  'devdraw.c', 'memwarp.c', 'memlwarp.c', 'devdup.c', 'devenv.c', 'devfs.c', 'devip.c', 'devip-posix.c',
  'devkbd.c', 'devlfd.c', 'devmnt.c', 'devmouse.c', 'devpipe.c', 'devroot.c',
  'devshr.c', 'devsrv.c', 'devtls.c', 'devcap.c', 'error.c', 'exportfs.c', 'exportq.c', 'parse.c',
  'pgrp.c', 'posix.c', 'procinit.c', 'qio.c', 'qlock.c',
  'sleep.c', 'stub.c', 'syscall.c', 'sysfile.c', 'waserror.c',
  include_directories: dt_inc,
  c_args: dt_args + ['-Werror=implicit-function-declaration'],
  override_options: dt_opts,
)

# The kernel side of the server, without the socket transport: an
# embedder links it with its own conn.c, notesock.c and main.c.
srv_core_args = srv_args + ['-DP9EMU_CPUTYPE="' + p9_cputype + '"'] + p9_guest_args
# With Xlib, the server lives on when the X server closes its connection.
x11_dep = dependency('x11', version: '>=1.7', required: false)
gui_args = x11_dep.found() ? ['-DHAVE_X11'] : []
p9emu_srvcore = static_library('p9emusrv', 'boot.c', 'devproc.c', 'devsd.c', 'gui-sdl.c', 'gui-x11.c',
  'devaudio.c', 'term.c', 'devtab.c', 'host.c', 'note.c', 'proc.c',
  include_directories: [p9emu_inc, dt_inc],
  c_args: srv_core_args + gui_args,
  dependencies: [dependency('sdl2'), x11_dep],
  override_options: srv_opts,
)
p9emu_srvcore_dep = declare_dependency(
  link_with: [p9emu_srvcore, dt_kern, dt_libip, dt_libsec, dt_libdraw, dt_libc],
  include_directories: [include_directories('.'), p9emu_inc, dt_inc],
  compile_args: srv_args + p9_guest_args,
  dependencies: [dependency('threads'), dependency('sdl2'), x11_dep],
)

p9emu_server = executable('p9emu-server', 'main.c', 'conn.c', 'notesock.c', 'srvmirror.c',
  include_directories: [p9emu_inc, dt_inc],
  c_args: srv_core_args + ['-DP9EMU_LIB="' + (get_option('prefix') / get_option('datadir') / 'p9emu') + '"',
    '-DP9EMU_SRCLIB="' + (meson.project_source_root() / 'rc') + '"'],
  override_options: srv_opts,
  link_with: [p9emu_srvcore, dt_kern, dt_libip, dt_libsec, dt_libdraw, dt_libc, libp9emu],
  dependencies: [dependency('threads'), dependency('sdl2'), x11_dep],
  install: true,
)
