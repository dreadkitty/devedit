# DevEdit 0.8.0 Testing Checklist

This checklist is for a first hands-on pass over the 0.8.0 release. Use a
throwaway directory and copies of files; the save and Replace All checks below
intentionally exercise destructive operations.

## Build and automated tests

On Debian/Devuan-family systems, install the build dependencies:

```sh
doas nala install build-essential meson ninja-build pkg-config \
  libgtk-3-dev libgtksourceview-4-dev xvfb
```

Build and run the full suite:

```sh
meson setup build
meson compile -C build
xvfb-run -a meson test -C build --print-errorlogs
./build/devedit --version
./build/devedit --selftest
```

Expected version: `DevEdit 0.8.0`. The Meson test suite should finish with
zero failures. If a display is available, `./build/devedit` launches the GUI.

## GUI smoke test

- [ ] Launch the editor; create a new document, type text, save it, close it,
      and reopen it.
- [ ] Open two or more files; switch tabs and use split view.
- [ ] Check syntax highlighting, line numbers, current-line highlight, and
      right-margin toggles.
- [ ] Confirm indentation guides align with nested spaces and tabs; toggle them
      from View and Preferences, then restart to verify the setting persists.
- [ ] On a fresh profile, confirm word wrap is enabled by default; turn it off,
      restart, and confirm the explicit off preference is preserved.
- [ ] Open Preferences and confirm Editor, Indentation, and Files are separate tabs;
      change one setting in each tab and verify it persists after restart.
- [ ] On an empty document, confirm the start hint is visible and disappears
      when typing; verify Open Folder is available from File and the Explorer,
      and the Command Palette action is available in the topbar.
- [ ] Try Find, Find/Replace, Quick Open (Ctrl+P), and the command palette
      (Ctrl+Shift+P).
- [ ] Exercise word completion (Ctrl+Space), word-wise movement/deletion, and
      bookmarks (F2).
- [ ] Change a document's indent mode/width from the status bar.
- [ ] Pin a tab, close/reopen the app, and confirm the pinned state is restored.
- [ ] Mark a document read-only, close/reopen the app, and confirm it remains
      read-only. Undo, Redo, typing, in-place Save, and encoding/line-ending
      changes from the status bar should not modify it.
- [ ] Try Save As back to the original path; it should be refused. Save As to a
      different path should export a separate copy without changing the source.
- [ ] Enable Auto-Save, modify a disposable file, and confirm it is saved
      without a modal interruption. Disable Auto-Save afterward.

## Save-safety checks

Use a disposable file in a temporary directory.

- [ ] Modify a file externally after opening it. Attempt to save in DevEdit;
      confirm external-change protection is shown and the external contents
      are not silently overwritten.
- [ ] Repeat with a file replaced by a different inode of the same size.
- [ ] Replace the path with a symlink to another disposable file; confirm
      DevEdit refuses to write through the symlink.
- [ ] Delete the target while a save is in progress; confirm it is not silently
      recreated without the explicit overwrite/retry path.
- [ ] Try saving to a path that another process creates during the save; the
      competing file must not be silently overwritten.
- [ ] Close a tab while a save is in progress; confirm no crash and that the
      save completes or cancels safely.
- [ ] While Save As is still in progress, try opening its destination in a
      second tab and starting another Save As to the same path; both duplicate
      operations should be prevented until the first save finishes.

## Workspace search and Replace All

Create a temporary workspace containing several text files with known
matches. Keep one matching file open with unsaved changes.

- [ ] Search the workspace; verify matches from disk files and unsaved open
      document snapshots are represented correctly.
- [ ] Run Replace All; verify closed matching files are updated and open
      documents are skipped (their unsaved buffers must remain unchanged).
- [ ] Verify replacement preserves file permissions and owner/group where
      the current user has permission to do so.
- [ ] Include a symlink and a FIFO in the workspace; confirm they are skipped
      rather than followed or blocked on.
- [ ] Change a target externally between search and replacement; confirm it
      is skipped instead of overwriting the external change.
- [ ] Use a large workspace; if the scan budget is reached, the result should
      explicitly say that the workspace scan limit was reached.
- [ ] Start Save As into a workspace file and run Replace All concurrently;
      the pending Save As target should be treated as reserved.
- [ ] While Save As is in progress, try opening its destination and try a
      second Save As to the same destination; neither should create a second
      writer or load stale contents.
- [ ] Close a tab while its save is in flight, then run Replace All against
      the same target; the detached save target should remain reserved until
      the save worker finishes.

## Session and recovery

- [ ] Open several files, move the cursor in each, pin one, mark another
      read-only, then restart. Confirm tabs, cursor positions, pin state, and
      read-only state are restored.
- [ ] Close the app with unsaved changes and verify the normal unsaved-changes
      protection remains in effect.

## Reporting a problem

When reporting a failure, include:

- DevEdit version (`./build/devedit --version`)
- OS and desktop environment
- The exact steps and expected/actual behavior
- Relevant terminal output
- Whether the automated suite passed (`meson test -C build --print-errorlogs`)

Do not include private files or sensitive document contents in bug reports.
