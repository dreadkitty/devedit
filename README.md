# DevEdit

A fast, safety-first, zero-telemetry text and code editor for Linux.
Native GTK 3 + GtkSourceView 4, written in C11. Local files only: no
networking, no shell execution, no telemetry.

## Features

- Syntax highlighting for many languages, with 6 curated dark themes
  (DevEdit Graphite, Dracula, Catppuccin Mocha, Nord, Tokyo Night, One Dark),
  each with a matching editor color scheme
- Editor guides and readability controls: indentation guides, word wrap, line numbers,
  current-line highlighting, right margin, whitespace markers, and bracket matching
- Tabs, split view with synchronized scrolling, and a workspace folder explorer
- Pin tabs (★) to protect them from accidental closing
- Session restore: previous tabs reopen on startup at their last cursor line,
  with pinned and read-only state preserved
- Workspace-wide search, including unsaved open documents, with optional
  regular-expression mode
- Workspace-wide Replace All: atomically rewrites matching files while
  skipping open documents and files changed externally
- Find & replace with whole-word and regular-expression modes
- Quick Open (Ctrl+P) and a command palette (Ctrl+Shift+P)
- Word completion (Ctrl+Space) with candidates from the open document
- Word-wise editing: Ctrl+Left/Right to move by word, Ctrl+Delete and
  Ctrl+Backspace to delete words
- Bookmarks for quick navigation (F2 to toggle, F2 again to remove)
- Live selection stats (words and characters) in the status bar
- Per-document indent mode (Spaces/Tab and width) selectable from the status bar
- Optional auto-save of modified files (every minute, off by default)
- Safe file I/O: atomic saves, external-change detection, permission and
  ownership preservation, optional backups
- Encoding and line-ending preservation: UTF-8 (with/without BOM), UTF-16
  LE/BE, and LF/CRLF/CR, with mixed-ending detection
- Refuses to open binary files, invalid UTF-8, FIFOs, and oversized files

## Requirements

- GTK 3 and GtkSourceView 4 (development files)
- meson and ninja

## Build

```sh
meson setup build
meson compile -C build
```

## Test

```sh
meson test -C build --print-errorlogs
```

The Meson test suite runs the built-in `--selftest` I/O checks plus
focused regression tests for editing commands, bookmarks, project search,
file indexing, document text helpers, word completion, workspace handling,
and appearance.

For a headless machine, run the suite under a virtual X server:

```sh
xvfb-run -a meson test -C build --print-errorlogs
```

You can also run the built-in I/O self-test directly:

```sh
./build/devedit --selftest
```

## Usage

```sh
./build/devedit [FILE...]
```

Files given on the command line are opened in tabs. See
`devedit --help` for options, and Help → Keyboard Shortcuts (F1) in the
app for the full list of shortcuts.

## License

Apache-2.0. See [LICENSE](LICENSE).
