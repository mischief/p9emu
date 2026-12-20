tap_src = files('libtap/tap.c')
tap_inc = include_directories('libtap')

test_tap = executable('test_tap', 'test_tap.c', tap_src,
  include_directories: tap_inc,
)
test('tap', test_tap, protocol: 'tap')

foreach t : ['aout', 'dir', 'stack']
  exe = executable('test_' + t, 'test_' + t + '.c', tap_src,
    dependencies: [libp9emu_dep],
    include_directories: tap_inc,
  )
  test(t, exe, protocol: 'tap')
endforeach

run_sh = files('run.sh')
foreach t : ['cat-stdin', 'cat-file', 'cat-missing', 'echo']
  test('run-' + t, run_sh,
    args: [t, p9emu_exe.full_path(), get_option('p9bin')],
    depends: [p9emu_exe],
  )
endforeach
