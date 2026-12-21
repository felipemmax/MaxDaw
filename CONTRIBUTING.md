# Contributing to MaxDaw

Thanks for your interest! Bug reports, ideas, docs and code are all welcome.

## Reporting bugs and asking for features

Open an [issue](https://github.com/felipemmax/MaxDaw/issues/new/choose). For a bug, include:

- what you ran (the `maxdaw` command line, or what you did in the window),
- what happened (stderr carries `{"error":{"code","message","hint"}}`) and what you expected,
- `maxdaw version` and your Windows version,
- if you can, the project folder or the smallest `project.json` that shows it.

## Development setup

You need Windows 10/11, Visual Studio 2022 with the C++ workload, Git and PowerShell.

```powershell
scripts/build.ps1                       # configure + build into ./build
scripts/test.ps1                        # run every test through CTest
scripts/test.ps1 -Filter '^core\.'      # a subset (CTest regex)
scripts/gen-docs.ps1                    # regenerate docs/COMMANDS.md
```

The scripts find the Visual Studio toolchain themselves; nothing needs to be on `PATH`. Every
script takes `-BuildDir <dir>` to work in a build directory of your own.

Read [`docs/DEVELOPING.md`](docs/DEVELOPING.md) for how to add a command, a built-in device, a
UI component and tests, [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md) before you change a
public interface, and [`AGENTS.md`](AGENTS.md) for the project's rules (written for agents, it
applies to everyone).

## Making a change

1. Fork the repository and create a branch from `main`.
2. Keep the change focused: one fix or feature per pull request.
3. Follow the existing style: `.clang-format` and `.editorconfig`, LF line endings
   (PowerShell scripts are CRLF). Our code compiles with **zero warnings at `/W4`**.
4. Every capability is a **command**. Adding one is a single new file; see
   "Adding a command" in [`docs/DEVELOPING.md`](docs/DEVELOPING.md). No feature may exist only
   in the GUI.
5. Add or update tests (`tests/core`, `tests/engine`, `tests/e2e`). Tests must not need
   third-party plugins or an audio device.
6. Changed a command? Run `scripts/gen-docs.ps1` and commit `docs/COMMANDS.md`; a test
   fails when it is stale.
7. If code and `docs/ARCHITECTURE.md` disagree, fix one of them in the same change.
8. Add a line under `## [Unreleased]` in [`CHANGELOG.md`](CHANGELOG.md) for anything a
   user would notice (Added / Changed / Fixed / Removed).
9. Run `scripts/test.ps1` and open a pull request describing what changed and why.

Comments explain constraints that are not obvious from the code, nothing else.

## Running hosts during development

Tests and manual experiments should not touch your real data or your running host:

```powershell
$env:MAXDAW_DATA_DIR = "$PWD\.scratch-data"
build/bin/maxdaw --instance dev project.new --name Test
build/bin/maxdaw --instance dev host stop --discard
```

Always stop the hosts you started. `docs/DEVELOPING.md` also covers checking UI changes with
`ui.screenshot` and testing real plugins with `selftest.plugins`.

## Releasing (maintainers)

1. Set the new version in `CMakeLists.txt` (`project(MaxDaw VERSION x.y.z)`).
2. In `CHANGELOG.md`, rename `## [Unreleased]` to `## [x.y.z] - <date>`, add a new empty
   `## [Unreleased]` above it and update the links at the bottom.
3. Commit, then tag and push:

   ```powershell
   git tag vx.y.z
   git push origin main vx.y.z
   ```

The [Release workflow](.github/workflows/release.yml) checks that the tag, `CMakeLists.txt`
and `CHANGELOG.md` agree, builds portable binaries (static MSVC runtime), runs the tests,
packages `MaxDaw-x.y.z-windows-x64.zip` and publishes a GitHub release whose notes are that
version's changelog section. People watching the repository's releases are notified.

To try the package locally:

```powershell
scripts/build.ps1 -BuildDir build-release -Config Release -StaticRuntime
scripts/package.ps1 -BuildDir build-release           # -> dist/
scripts/release-notes.ps1 -Version x.y.z              # the notes the release will get
```

## License of contributions

MaxDaw is licensed under the [AGPL-3.0](LICENSE). By submitting a contribution you agree
that it is licensed under the same terms.

## Code of conduct

Everyone taking part is expected to follow the [Code of Conduct](CODE_OF_CONDUCT.md).
