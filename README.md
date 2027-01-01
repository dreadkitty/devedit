# DevEdit

![CI](https://github.com/dreadkitty/devedit/actions/workflows/ci.yml/badge.svg)
![License](https://img.shields.io/github/license/dreadkitty/devedit)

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
- MRU tab switching: `Ctrl+Tab` / `Ctrl+Shift+Tab` walk the
  most-recently-used tab order (rapid presses go deeper; `Escape` or a
  click ends the walk)
- Minimap overview strip beside each editor with a viewport indicator; visibility is controlled from **View → Show Minimap**, **Preferences → Editor → Show minimap**, or `Ctrl+Shift+M`, and remembered between launches
  click it to jump to that part of the document
- Sticky scroll: the enclosing function or block header stays pinned at
  the top of the editor when you scroll deep into it
- Collapsible sidebar: click the **DevEdit logo** in the topbar (or `Ctrl+B`)
- Pin tabs (★) to protect them from accidental closing
- Session restore: previous tabs reopen on startup at their last cursor line,
  with pinned and read-only state preserved
- Crash recovery: unsaved changes (including untitled notes) are
  snapshotted automatically and restored on next launch if the editor
  was killed
- Rainbow brackets: bracket characters are colorized by nesting depth
  with a cycling six-color palette that adapts to the active theme
- Workspace-wide search, including unsaved open documents, with optional
  regular-expression mode
- Workspace-wide Replace All: atomically rewrites matching files while
  skipping open documents and files changed externally
- Find & replace with whole-word and regular-expression modes
- Quick Open (`Ctrl+P`) and a command palette (`Ctrl+Shift+P`), both with
  ranked fuzzy matching: exact substring and word-boundary matches float
  to the top of the results
- Word completion (`Ctrl+Space`) with candidates from all open documents
- Word-wise editing: `Ctrl+Left/Right` to move by word, `Ctrl+Delete` and
  `Ctrl+Backspace` to delete words
- Rectangular (block) selection with `Ctrl+Shift+drag`; `Ctrl+C`/`Ctrl+X`/`Ctrl+V`/
  `Delete` work block-wise, `Escape` cancels
- Multi-cursor editing: `Ctrl+click` adds or removes a cursor, typing,
  backspace, enter, and arrow keys apply to every cursor; `Escape` or a
  plain click collapses to one cursor
- Bookmarks for quick navigation (`F2` to toggle, `F2` again to remove)
- Live selection stats (words and characters) in the status bar
- Per-document indent mode (Spaces/Tab and width) selectable from the status bar
- Optional auto-save of modified files (every minute, off by default)
- Safe file I/O: atomic saves, external-change detection, permission and
  ownership preservation, optional backups
- Encoding and line-ending preservation: UTF-8 (with/without BOM), UTF-16
  LE/BE, and LF/CRLF/CR, with mixed-ending detection
- Refuses to open binary files, invalid UTF-8, FIFOs, and oversized files
- `Ctrl+mouse wheel` zooms the editor text

## Requirements

- GTK 3 and GtkSourceView 4 (development files)
- meson and ninja
- A C11 compiler (gcc or clang)

### Devuan / Debian

```sh
doas apt install git build-essential meson ninja-build pkg-config \
    libgtk-3-dev libgtksourceview-4-dev xvfb
```

(`xvfb` is only needed for the headless test suite.)

## Build

```sh
git clone https://github.com/dreadkitty/devedit
cd devedit
meson setup build
meson compile -C build
```

Install the editor and its bundled themes (default prefix: `/usr/local`):

```sh
doas meson install -C build
```

> Uninstalled builds load color schemes from `data/styles/`. System installs
> also install the bundled schemes under `share/devedit/styles/`, so the
> source tree can be removed after installation.

## Test

```sh
meson test -C build --print-errorlogs
```

Expected result: **Ok: 25, Fail: 0**.

The Meson test suite runs the built-in `--selftest` I/O checks plus
focused regression tests for save races, editing commands, bookmarks,
project search, file indexing, document text helpers, word completion,
workspace handling, appearance, minimap rendering, rectangular selection,
multi-cursor editing, sticky scroll, crash recovery, rainbow brackets,
fuzzy matching, MRU tab cycling, theme definitions, preference loading and
saving, recent-files history, closed-tab history, session restore state,
GTK stylesheet validity for every theme, and a GUI smoke test that builds
the real window and verifies every theme's editor color scheme.

For a headless machine, run the suite under a virtual X server:

```sh
xvfb-run -a meson test -C build --print-errorlogs
```

You can also run the built-in I/O self-test directly:

```sh
./build/devedit --selftest    # selftest: 34 passed, 0 failed
./build/devedit --version     # DevEdit 0.8.0
```

## Usage

```sh
./build/devedit [FILE...]
```

Files given on the command line are opened in tabs. See
`devedit --help` for options, and Help → Keyboard Shortcuts (`F1`) in the
app for the full list.

### Common shortcuts

| Shortcut | Action |
| --- | --- |
| `Ctrl+N` / `Ctrl+O` | New tab / Open file |
| `Ctrl+S` / `Ctrl+Shift+S` | Save / Save As |
| `Ctrl+W` / `Ctrl+Q` | Close tab / Quit |
| `Ctrl+P` | Quick Open (go to file) |
| `Ctrl+Shift+P` | Command palette |
| `Ctrl+F` / `F3` / `Shift+F3` | Find / Find next / Find previous |
| `Ctrl+B` | Toggle sidebar (or click the DevEdit logo) |
| `Ctrl+Shift+E` / `Ctrl+Shift+F` | Explorer / Workspace search |
| `Ctrl+Space` | Word completion |
| `F2` | Toggle bookmark |
| `F5` | Reload from disk |
| `F1` | Keyboard shortcuts overlay |
| `Ctrl+mouse wheel` | Zoom text |

## Themes

Six curated dark themes, switchable via **View → Theme**:

- **DevEdit Graphite** (default)
- **Dracula**
- **Catppuccin Mocha**
- **Nord**
- **Tokyo Night**
- **One Dark**

Each theme ships its own GtkSourceView color scheme in `data/styles/`, so
the editor canvas, line-number gutter, current line, and selection always
match the application chrome.

## Configuration

Preferences, session state, and the workspace root live in:

```
~/.config/devedit/devedit.conf
```

Delete that file to reset everything (theme, window size, recent files,
session) to defaults.

## Safety & privacy

- Atomic saves via temporary file + rename, with TOCTOU re-checks
- Resolves file symlinks to canonical target paths; refuses symlink swaps, non-regular files, and files over 50 MB when loading
- External modifications are detected before saving
- No networking, no shell execution, no telemetry, no analytics

## Project layout

```
src/            application sources (C11)
data/styles/    bundled GtkSourceView color schemes for the themes
tests/          regression test suites and the save-race interposer
```

## License

The DevEdit application is licensed under Apache-2.0; the bundled
GtkSourceView-derived Graphite style scheme retains LGPL-2.1-or-later terms.
See [LICENSE](LICENSE), [COPYING.LESSER](COPYING.LESSER), and
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
