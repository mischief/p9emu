project('p9emu', 'c',
  version: '0.1',
  license: 'ISC',
  meson_version: '>=1.1',
  default_options: [
    'buildtype=debugoptimized',
    'c_std=c17',
    'warning_level=3',
    'werror=true',
    'b_pie=true',
  ])

cc = meson.get_compiler('c')

# Linux only: syscall user dispatch, ucontext registers, MAP_FIXED_NOREPLACE.
add_project_arguments('-D_GNU_SOURCE', language: 'c')
# Frame pointers, also in leaf functions, so perf --call-graph fp works.
add_project_arguments('-fno-omit-frame-pointer', language: 'c')
add_project_arguments(meson.get_compiler('c').get_supported_arguments(
  '-mno-omit-leaf-frame-pointer'), language: 'c')

# Hardening: warnings (from openbsd-gitea-runner)
hardening_args = [
  '-Wnull-dereference',
  '-Warray-bounds',
  '-Wsign-conversion',
  '-Wfloat-equal',
  '-Wformat',
  '-Wformat-security',
  '-Wuninitialized',
  '-Wshadow',
  '-Wimplicit-fallthrough',
  '-Wswitch',
  '-Wstrict-prototypes',
  '-Wmissing-prototypes',
  '-Wmissing-declarations',
  '-Wvla',
  '-Walloca',
  '-Wshift-overflow',
  '-Wframe-larger-than=2048',
  '-Wreturn-stack-address',
  '-Wuseless-cast',
  '-fsanitize-trap=all',
]

foreach a : hardening_args
  if cc.has_argument(a)
    add_project_arguments(a, language: 'c')
  endif
endforeach


# Suppress noisy warnings that don't apply cleanly across compilers
suppress_args = ['-Wno-unused-parameter']

foreach a : suppress_args
  if cc.has_argument(a)
    add_project_arguments(a, language: 'c')
  endif
endforeach

p9emu_inc = include_directories('.')

# The Plan 9 name of the host CPU: the client runs only its binaries.
p9_cputypes = {'x86_64': 'amd64', 'aarch64': 'arm64'}
if host_machine.cpu_family() not in p9_cputypes
  error('p9emu runs on x86_64 and aarch64 only')
endif
p9_cputype = p9_cputypes[host_machine.cpu_family()]

# A server for an interpreter: the guest's a.out layout and cputype.
p9_guest_args = []
if get_option('guest') == 'arm64'
  p9_guest_args = ['-DP9EMU_GUEST_ARM64=1']
endif
p9_client = get_option('guest') == 'host'

p9_compat = []
if not meson.get_compiler('c').has_function('strlcpy', prefix: '#include <string.h>',
    args: '-D_GNU_SOURCE')
  add_project_arguments('-DP9EMU_NEED_STRLCPY', language: 'c')
  p9_compat += 'strlcpy.c'
endif

# Older compilers, such as gcc 12, lack the option.
no_sanitize_trap = meson.get_compiler('c').get_supported_arguments('-fno-sanitize-trap=all')

# Linux has syscall user dispatch on x86_64 only. A seccomp filter works
# on both.
p9_trap = get_option('trap')
if p9_trap == 'auto'
  p9_trap = p9_cputype == 'amd64' ? 'sud' : 'seccomp'
endif

subdir('third_party/drawterm')
subdir('lib')
subdir('rc')
subdir('server')
if p9_client
  subdir('src')
endif
subdir('man')

if get_option('tests') and p9_client
  subdir('test')
  subdir('fuzz')
endif

cppcheck = find_program('cppcheck', required: false)
if cppcheck.found()
  run_target('cppcheck',
    command: [
      cppcheck,
      '--project=' + meson.project_build_root() / 'compile_commands.json',
      '--enable=warning,style,performance,portability',
      '--std=' + get_option('c_std'),
      '--suppress=normalCheckLevelMaxBranches',
      '--error-exitcode=1',
    ],
  )
endif
