# GitHub CI

## Setup

- **Runners:** the jobs run on the GitHub-hosted runners `ubuntu-24.04`,
  `ubuntu-24.04-arm`, `ubuntu-26.04`, `ubuntu-26.04-arm`, `windows-2025`,
  `windows-11-arm`, `macos-15` and `macos-26`. The jobs need no container
  images and no packages.
- **Triggers:** pushes run the workflows only for the `libqemu_` branch. The
  other branches are built and tested in their pull requests. A new push to a
  pull request cancels the run of the previous push. Scheduled runs start
  only for the default branch of the repository.

## Scripts

The `run:` of a step only calls a script and has no shell or PowerShell code,
so that linters and editors can check and highlight all of the code.

The scripts in `.github/scripts/` are CI-aware: they take their inputs from
the variables of the workflows (`QUIC_*`) and of GitHub Actions (`GITHUB_*`).
The steps call the scripts at the top level of the directory. The helpers in
`.github/scripts/util/` are only for these scripts.

The scripts in `quic/` are CI-unaware: they take their inputs as options, so
developers can run them too. See [`quic/README.md`](../quic/README.md).

## Dependencies

The jobs install their dependencies on the runner:

- **Ubuntu:** `quic/install-build-deps.sh` installs the packages from the
  Ubuntu servers. The aarch64 builds run on Arm runners, so they do not
  cross-compile.
- **Windows:** the builds cross-compile on Ubuntu 26.04.
  `.github/scripts/install-windows-deps.sh` installs llvm-mingw
  and the MSYS2 packages with `quic/install-windows-deps.sh` and keeps them
  in a cache. The key of the cache is the hash of
  `quic/install-windows-deps.sh` and `quic/mingw_packages.json.txt`, so a
  change to the pinned versions makes a new cache. A pull request can use the
  caches of its base branch, but only that pull request can use the caches
  that it saves. GitHub deletes caches that are not used for 7 days.
- **macOS:** `quic/install-build-deps.sh` installs the packages with
  Homebrew.

`check-tcg` builds the Hexagon tests in the container
`qemu/debian-hexagon-cross`, which has the Hexagon cross toolchain of
CodeLinaro. The builds with `QUIC_BUILD_TESTS` build this image from
`tests/docker/dockerfiles/debian-hexagon-cross.docker` with
`tests/docker/docker.py`. This takes approximately 3 minutes.

## Preserved artifacts

The nightly keeps the builds of `ubuntu-24.04-x86_64`, `ubuntu-24.04-aarch64`,
`ubuntu-26.04-x86_64`, `ubuntu-26.04-aarch64`, `windows-x86_64`,
`windows-aarch64` and `macOS-15` for 7 days; other runs keep them for 1 day.
Other builds are kept for 1 day.

## Tests

The Ubuntu 24.04 x86_64 and sanitizer test jobs run `check-functional`,
which runs the `func-thorough` suite with `meson test` in one job per build.
The `check` jobs also run the `func-quick` tests. The no-idef-parser build runs
only `check` and `check-tcg`.

The sanitizer test job sets `QUIC_FUNCTIONAL_EXCLUDE_BUILD` to exclude
`func-hexagon-minivm_linux`: with the sanitizers, qemu-system-hexagon does not
exit within 30 seconds of the guest requesting the power off. The exclusions
are passed to `meson test` with `--exclude`.

Failed-test artifacts are kept for 4 days.
