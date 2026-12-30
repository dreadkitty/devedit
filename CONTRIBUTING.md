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

## Working together

- Several contributors (including other coding agents) work in this
  repository. Coordinate through pull requests: comment before starting
  large changes to the same files.
- Do not force-push branches that other people may be using.
- Prefer small, reviewable pull requests over large rewrites.
