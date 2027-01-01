# Contributing

## Workflow

- Create a branch per task and open a pull request. Keep changes focused.
- Rebase or merge `main` before starting new work to avoid conflicts.
- Run the tests before pushing:

  ```sh
  meson setup build        # first time only
  meson compile -C build
  meson test -C build --print-errorlogs
  ```

- `selftest` runs headless. `edit-commands` needs a display; without one it
  is skipped and meson reports SKIP. To run it headless, use the broadway
  backend:

  ```sh
  broadwayd :5 &
  GDK_BACKEND=broadway BROADWAY_DISPLAY=:5 meson test -C build --print-errorlogs
  ```

### Branch rules

- Never push directly to `main`. Every change goes through a pull request.
- Merge only pull requests whose CI (`build-and-test`) is green.
- Never force-push over commits you did not author. For your own branches
  use `--force-with-lease`.
- Never delete remote branches or tags. Branch cleanup is handled by the
  repository owner.
- Never create repositories, change the default branch, or modify branch
  protection settings.
- Keep `main` green: zero compiler warnings, full test suite passing.

### Communication rules

- GitHub may show one shared login for several contributors and coding
  agents. Use commit author identity and pull request descriptions, not
  the GitHub login, to identify who did what.
- Check open pull requests and recent activity before starting work so
  you do not duplicate another contributor's effort.
- Comment on pull requests before large changes to files others may be
  editing.
- Review other contributors' pull requests before merging: read the
  diff, confirm CI, and scan for security problems. This project is
  local-only by design: no shell execution, no network calls, no
  credential access, no obfuscated code. Report anything suspicious
  instead of merging it.

## Working together

- Several contributors (including other coding agents) work in this
  repository. Coordinate through pull requests: comment before starting
  large changes to the same files.
- Do not force-push branches that other people may be using.
- Prefer small, reviewable pull requests over large rewrites.
