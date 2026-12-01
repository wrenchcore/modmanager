# Contributing

## Build and check

See [Build from source](README.md#build-from-source) for what to install. Before you open a pull request, run:

```sh
make deps
make test
```

`make test` checks formatting, runs `go vet` for macOS or Linux and for Windows, the Go tests with the race detector, the C tests with AddressSanitizer, and builds the plugin. A pull request is merged only when it passes, and CI runs the same command.

To try a change in a game, close the game and run `make dev GAME_DIR=<game folder>`.

## Rules for changes

- The plugin (`native/`) and the Go package `manifest` read `mod.json` by the same rules and give the same messages. A change to either goes into both, with a case in `manifest/testdata/manifests.json`, which both test suites read.
- The bus and the `.fat` reader live in [the SDK's `runtime/bus`](https://github.com/wrenchcore/sdk/tree/HEAD/runtime/bus) and [github.com/wrenchcore/disrupt](https://github.com/wrenchcore/disrupt); a change to either goes there, and this repository moves to the new commit (`go get github.com/wrenchcore/sdk/runtime/bus`, `DISRUPT_VERSION` in the `Makefile`).- A fixed bug comes with the test that fails without the fix.
- Comments state facts: a constraint, an ordering, the reason a branch exists. They do not restate the code.
- The plugin must never leave the game's own files damaged: any step that writes into `data_win64` leaves a consistent index and `.dat` behind if the game stops right after it.

## Commits and pull requests

Commit messages and pull request titles follow [Conventional Commits](https://www.conventionalcommits.org): `feat: ...`, `fix: ...`, `docs: ...`. Releases are made from them: `feat` raises the minor version, `fix` the patch version, and both go into the changelog.

Keep one logical change per pull request.

## Reporting bugs

Open an [issue](https://github.com/wrenchcore/modmanager/issues/new/choose) with `mods\modmanager.log` attached. Report vulnerabilities privately as [SECURITY.md](SECURITY.md) describes.
