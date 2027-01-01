project('devedit', 'c',
  version: '0.8.0',
  license: 'Apache-2.0',
  meson_version: '>= 1.4.0',
  default_options: ['c_std=c11', 'warning_level=2'])

deps = [
  dependency('gtk+-3.0'),
  dependency('gtksourceview-4'),
  dependency('gio-unix-2.0'),
]

# Absolute path to the bundled GtkSourceView style schemes, baked in at
# build time. Rebuild after moving the source tree.
conf = configuration_data()
conf.set_quoted('DEEDIT_STYLES_DIR', meson.current_source_dir() / 'data' / 'styles')
conf.set_quoted('DEEDIT_INSTALLED_STYLES_DIR',
  get_option('prefix') / get_option('datadir') / 'devedit' / 'styles')
configure_file(output: 'config.h', configuration: conf)

# LeakSanitizer suppressions for fontconfig/pango library-internal caches.
lsan_supp = configure_file(input: 'tests/lsan.supp', output: 'lsan.supp',
  copy: true)

devedit = executable('devedit',
  sources: files(
    'src/devedit.c',
    'src/appearance.c',
    'src/bookmarks.c',
    'src/completion.c',
    'src/document_text.c',
    'src/edit_commands.c',
    'src/file_index.c',
    'src/project_search.c',
    'src/workspace.c',
    'src/minimap.c',
    'src/rectsel.c',
    'src/multicur.c',
    'src/sticky.c',
    'src/recovery.c',
    'src/rainbow.c',
    'src/fuzzy.c',
    'src/mru.c',
    'src/dialogs.c',
    'src/shortcuts.c',
    'src/palette.c',
    'src/themes.c',
    'src/prefs.c',
    'src/recent.c',
    'src/closed.c',
    'src/session.c',
  ),
  dependencies: deps,
  include_directories: include_directories('.'),
  install: true,
)

test('selftest', devedit, args: '--selftest')

# Builds the real window under a display (xvfb-run in CI) and verifies the
# chrome structure: menu bar populated, buttons present, tabs working.
# Leak detection is off for this test: it exits from main() without GTK
# teardown, so every UI object shows up as a process-exit leak. Leak
# checking is covered by the other suites.
test('gui-smoke', devedit, args: '--smoke-test', timeout: 60,
  env: ['ASAN_OPTIONS=detect_leaks=0'])

# Deterministic mid-save replacement race: an LD_PRELOAD shim swaps the save
# target's inode during the temporary file's fsync. The race selftest skips
# unless DEVEDIT_RACE_TEST is set, so the plain selftest run is unaffected.
dl_dep = meson.get_compiler('c').find_library('dl', required: false)

save_race_preload = shared_library('save-race-preload',
  sources: files('tests/save_race_preload.c'),
  dependencies: dl_dep,
  install: false,
)

# The LD_PRELOAD shim must not precede the ASan runtime in the initial
# library list, so the link-order check is disabled for this test only.
test('save-race', devedit, args: '--selftest',
  env: ['LD_PRELOAD=' + save_race_preload.full_path(), 'DEVEDIT_RACE_TEST=1',
        'ASAN_OPTIONS=verify_asan_link_order=0'],
  timeout: 60)

edit_commands_test = executable('edit-commands-test',
  sources: files('tests/edit_commands_test.c', 'src/edit_commands.c'),
  dependencies: deps,
  include_directories: include_directories('src'),
  install: false,
)

test('edit-commands', edit_commands_test)

bookmarks_test = executable('bookmarks-test',
  sources: files('tests/bookmarks_test.c', 'src/bookmarks.c'),
  dependencies: deps,
  include_directories: include_directories('src'),
  install: false,
)

test('bookmarks', bookmarks_test)

project_search_test = executable('project-search-test',
  sources: files('tests/project_search_test.c', 'src/project_search.c'),
  dependencies: deps,
  include_directories: include_directories('src'),
  install: false,
)

# Widget creation shapes text, triggering fontconfig/pango one-time global
# caches; suppress those library-internal stacks (tests/lsan.supp).
test('project-search', project_search_test,
  env: ['LSAN_OPTIONS=suppressions=' + lsan_supp.full_path()])

file_index_test = executable('file-index-test',
  sources: files('tests/file_index_test.c', 'src/file_index.c'),
  dependencies: deps,
  include_directories: include_directories('src'),
  install: false,
)

test('file-index', file_index_test)

document_text_test = executable('document-text-test',
  sources: files('tests/document_text_test.c', 'src/document_text.c'),
  dependencies: deps,
  include_directories: include_directories('src'),
  install: false,
)

test('document-text', document_text_test)

completion_test = executable('completion-test',
  sources: files('tests/completion_test.c', 'src/completion.c'),
  dependencies: deps,
  include_directories: include_directories('src'),
  install: false,
)

test('completion', completion_test)

workspace_test = executable('workspace-test',
  sources: files('tests/workspace_test.c', 'src/workspace.c'),
  dependencies: deps,
  include_directories: include_directories('src'),
  install: false,
)

test('workspace', workspace_test, protocol: 'exitcode', timeout: 30)

appearance_test = executable('appearance-test',
  sources: files('tests/appearance_test.c', 'src/appearance.c'),
  dependencies: deps,
  include_directories: include_directories('src'),
  install: false,
)

test('appearance', appearance_test)

minimap_test = executable('minimap-test',
  sources: files('tests/minimap_test.c', 'src/minimap.c'),
  dependencies: deps,
  include_directories: include_directories('src'),
  install: false,
)

# See project-search: suppress fontconfig/pango library-internal caches.
test('minimap', minimap_test,
  env: ['LSAN_OPTIONS=suppressions=' + lsan_supp.full_path()])

rectsel_test = executable('rectsel-test',
  sources: files('tests/rectsel_test.c', 'src/rectsel.c'),
  dependencies: deps,
  include_directories: include_directories('src'),
  install: false,
)

test('rectsel', rectsel_test)

install_data('devedit.desktop',
  install_dir: get_option('datadir') / 'applications')
install_data('devedit.svg',
  install_dir: get_option('datadir') / 'icons' / 'hicolor' / 'scalable' / 'apps')
install_subdir('data/styles',
  install_dir: get_option('datadir') / 'devedit')
install_data('LICENSE', 'COPYING.LESSER', 'THIRD_PARTY_NOTICES.md',
  install_dir: get_option('datadir') / 'licenses' / 'devedit')

multicur_test = executable('multicur-test',
  sources: files('tests/multicur_test.c', 'src/multicur.c'),
  dependencies: deps,
  include_directories: include_directories('src'),
  install: false,
)

test('multicur', multicur_test)

sticky_test = executable('sticky-test',
  sources: files('tests/sticky_test.c', 'src/sticky.c'),
  dependencies: deps,
  include_directories: include_directories('src'),
  install: false,
)

test('sticky', sticky_test)

recovery_test = executable('recovery-test',
  sources: files('tests/recovery_test.c', 'src/recovery.c'),
  dependencies: deps,
  include_directories: include_directories('src'),
  install: false,
)

test('recovery', recovery_test)

rainbow_test = executable('rainbow-test',
  sources: files('tests/rainbow_test.c', 'src/rainbow.c'),
  dependencies: deps,
  include_directories: include_directories('src'),
  install: false,
)

test('rainbow', rainbow_test)

fuzzy_test = executable('fuzzy-test',
  sources: files('tests/fuzzy_test.c', 'src/fuzzy.c'),
  dependencies: deps,
  include_directories: include_directories('src'),
  install: false,
)

test('fuzzy', fuzzy_test)

mru_test = executable('mru-test',
  sources: files('tests/mru_test.c', 'src/mru.c'),
  dependencies: deps,
  include_directories: include_directories('src'),
  install: false,
)

test('mru', mru_test)

themes_test = executable('themes-test',
  sources: files('tests/themes_test.c', 'src/themes.c', 'src/appearance.c'),
  dependencies: deps,
  include_directories: include_directories('src'),
  install: false,
)

test('themes', themes_test)

prefs_test = executable('prefs-test',
  sources: files('tests/prefs_test.c', 'src/prefs.c'),
  dependencies: deps,
  include_directories: include_directories('src'),
  install: false,
)

test('prefs', prefs_test)

recent_test = executable('recent-test',
  sources: files('tests/recent_test.c', 'src/recent.c'),
  dependencies: deps,
  include_directories: include_directories('src'),
  install: false,
)

test('recent', recent_test)

closed_test = executable('closed-test',
  sources: files('tests/closed_test.c', 'src/closed.c'),
  dependencies: deps,
  include_directories: include_directories('src'),
  install: false,
)

test('closed', closed_test)

session_test = executable('session-test',
  sources: files('tests/session_test.c', 'src/session.c'),
  dependencies: deps,
  include_directories: include_directories('src'),
  install: false,
)

test('session', session_test)

css_test = executable('css-test',
  sources: files('tests/css_test.c', 'src/themes.c', 'src/appearance.c'),
  dependencies: deps,
  c_args: '-Wno-deprecated-declarations',
  include_directories: include_directories('src'),
  install: false,
)

test('css', css_test)
