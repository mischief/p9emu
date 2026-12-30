tap_src = files('libtap/tap.c')
tap_inc = include_directories('libtap')

test_tap = executable('test_tap', 'test_tap.c', tap_src,
  include_directories: tap_inc,
)
test('tap', test_tap, protocol: 'tap')

foreach t : ['aout', 'stack']
  exe = executable('test_' + t, 'test_' + t + '.c', tap_src,
    dependencies: [libp9emu_dep],
    include_directories: tap_inc,
  )
  test(t, exe, protocol: 'tap')
endforeach

ninep = executable('ninep', 'ninep.c')

run_sh = files('run.sh')
foreach t : ['cat-stdin', 'cat-file', 'cat-missing', 'echo', 'ls-root', 'rc-pipe',
    'rc-status', 'wait-times', 'bind-exec', 'bind-private', 'rfork-n', 'union', 'env-boot', 'env-group', 'env-private', 'env-large', 'eqlock-note', 'root-mtpt', 'boot-int', 'boot-ns', 'bootfile', 'bootns', 'title', 'intr', 'ctl', 'dbg', 'broken', 'nsec', 'audio', 'srv-mirror', 'acid', 'bigwrite', 'acid-new', 'udp', 'announce-addr', 'autostart', 'server-log', 'bin-name', 'opt-c', 'draw-term', 'x-lost', 'ppid', 'nomnt',
    'note-pipe', 'note-sigint', 'proc-note', 'note-cc', 'avx-note', 'srv', 'shr', 'tty-cons', 'dup', 'proc-ps', 'proc-status', 'proc-files', 'proc-kill', 'threads', 'fork-copy',
    'newns', 'srv-boot', 'boot', 'daemon-pipe', 'plumb', 'webfs', 'draw', 'flush-wait']
  test('run-' + t, run_sh,
    args: [t, p9emu_exe.full_path(), p9emu_server.full_path(), get_option('p9root')],
    depends: [p9emu_exe, p9emu_server, ninep],
    env: {'P9_CPUTYPE': p9_cputype, 'NINEP': ninep.full_path()},
  )
endforeach
