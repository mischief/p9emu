man1 = files('p9emu.1', 'p9emu-server.1')

install_man(man1)

mandoc = find_program('mandoc', required: false)
if mandoc.found()
  test('mandoc-lint', mandoc,
    args: ['-Tlint', '-Werror'] + man1,
    suite: 'docs',
  )
endif
