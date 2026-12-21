# drawterm kernel and libc for the p9emu server. The files are unchanged
# copies of drawterm; p9emu replaces some of them in server/. UBSan is off
# here: drawterm passes NULL with length 0 to memmove. ASan stays on.
dt_args = ['-w', '-fplan9-extensions', '-Wno-implicit-function-declaration', '-Wno-int-conversion',
  '-Wno-incompatible-pointer-types', '-DPTHREAD', '-D_THREAD_SAFE', '-D_REENTRANT', '-fno-sanitize-trap=all',
  '-fno-sanitize=undefined']
dt_opts = ['c_std=gnu11', 'warning_level=0', 'werror=false']
dt_inc = include_directories('.', 'include', 'kern')

dt_libc = static_library('dtlibc',
  run_command('sh', '-c', 'ls libc/*.c', check: true).stdout().strip().split('\n'),
  include_directories: dt_inc,
  c_args: dt_args,
  override_options: dt_opts,
)

dt_libip = static_library('dtip',
  files('libip/bo.c', 'libip/classmask.c', 'libip/eipfmt.c', 'libip/ipaux.c',
    'libip/parseip.c'),
  include_directories: dt_inc,
  c_args: dt_args,
  override_options: dt_opts,
)

# TLS for devtls: drawterm's libsec and libmp, without the assembly.
dt_libsec = static_library('dtsec',
  run_command('sh', '-c', 'ls libsec/*.c libmp/*.c', check: true).stdout().strip().split('\n'),
  include_directories: dt_inc,
  # With _GNU_SOURCE, glibc declares a C23 fmul; curve25519.c has its own.
  c_args: dt_args + ['-U_GNU_SOURCE'],
  override_options: dt_opts,
)

# Drawing for devdraw.
dt_libdraw = static_library('dtdraw',
  run_command('sh', '-c', 'ls libdraw/*.c libmemdraw/*.c libmemlayer/*.c', check: true).stdout().strip().split('\n'),
  include_directories: dt_inc,
  c_args: dt_args,
  override_options: dt_opts,
)

dt_kern_src = files(
  'kern/alloc.c', 'kern/allocb.c', 'kern/chan.c', 'kern/data.c', 'kern/dev.c',
  'kern/devip.c',
  'kern/devdraw.c', 'kern/devkbd.c', 'kern/devmnt.c',
  'kern/devpipe.c', 'kern/devtls.c',
  'kern/error.c', 'kern/parse.c', 'kern/pgrp.c', 'kern/posix.c',
  'kern/procinit.c', 'kern/qio.c', 'kern/qlock.c', 'kern/rendez.c',
  'kern/rwlock.c', 'kern/sleep.c', 'kern/sysfile.c',
  'kern/waserror.c', 'posix-amd64/tas.c', 'exportfs/exportfs.c', 'exportfs/exportsrv.c',
)
