# DevEdit

A fast, safety-first, zero-telemetry text and code editor for Linux.
Native GTK 3 + GtkSourceView 4, written in C11. Local files only: no
networking, no shell execution, no telemetry.

## Features

- Syntax highlighting for many languages, with 10 built-in themes (dark and light)
- Tabs, split view, and a workspace folder explorer
- Workspace-wide search, including unsaved open documents, with optional
  regular-expression mode
- Find & replace with whole-word and regular-expression modes
- Quick Open (Ctrl+P) and a command palette (Ctrl+Shift+P)
- Bookmarks for quick navigation (F2 to toggle, F2 again to remove)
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

The test target runs the built-in `--selftest` I/O suite. You can also run
it directly:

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

MIT. See [LICENSE](LICENSE).
