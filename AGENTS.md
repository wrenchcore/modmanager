# modmanager

Watch Dogs Mod Manager: the plugin `WDModManager.asi` that loads a mods folder into Watch Dogs 2, its installer, and
the Go packages mods and the SDK use to read `mod.json` and to call the mod manager's service on the bus. A released
product for players, unlike the libraries it builds on.

- It owns the mods folder, its packages (`.wcmod`) and the patch slot in `data_win64`, nothing else: it runs no
  mod's code, which the SDK's host takes from its list of mods (`service.OnChanged`, `List`). The bus is
  the SDK's `github.com/wrenchcore/sdk/runtime/bus`, the `.fat` reader `github.com/wrenchcore/disrupt` (`native/`),
  both at a pinned commit (`go.mod`, `DISRUPT_VERSION` in the `Makefile`). Only the bus's C client is built into the
  plugin, so it needs no SDK installed: without the SDK's router the service is not served and mods' game files load
  as before. A change to them goes there first, then the pin moves here.
- What is installed keeps working with new builds: the `modmanager` service's methods and their fields, its topic,
  `mod.json`'s rules, the package's layout, the slot `patch3` with its marker `patch3.modmanager`, and the files and
  log names the README tells players about. A change to one changes `native/` and the Go side together. The move to
  packages (2026-12-02) dropped mods' programs, `WDMODMANAGER_GAME_DIR` and folders with `mod.json`, by the
  maintainer's decision that mods run only as WebAssembly.
- A package has one job: `manifest` the rules of `mod.json`, `service` the client of the service; `native/` is the
  plugin (`plugin.c` the launch, the mods folder and the service, `package.c` a mod's package, `launch.c` the
  watcher, which the SDK's plugin also starts its router with), `manifest/native/` the C side of `manifest`,
  `installer/` the NSIS installer.
- The package's layout is the SDK's (`wd2/internal/wcmod` in Wrenchcore SDK); `native/package.c` reads it with the
  same rules and messages.
- `manifest` and `manifest/native/` apply the same rules with the same messages; both pass
  `manifest/testdata/manifests.json`, and a rule changes in both with a case there.
- The plugin never leaves the game's files damaged: every step that writes into `data_win64` leaves a consistent
  index and `.dat` behind if the game stops right after it.
- `native/` is C11: `manifest/native/` and `native/package.c` build anywhere and are tested with AddressSanitizer;
  the rest of `native/` builds for Windows only and is checked by `make test`'s Windows build.
- Every fact about Wine or the game comes from what was seen in the game; the comment says so, with the date.
- Releases come from the commits: release-please turns `feat` and `fix` into `VERSION`, `CHANGELOG.md` and a tag;
  never edit those by hand. `VERSION` is built into the plugin.
- Every source file, tests included, starts with a header: a block that lets a reader understand the file without
  reading its code. It says why the file exists and what it does; for a file format or a wire body, the layout field
  by field (an aligned table where fields line up); for a procedure such as a launch, its steps in order; for tests,
  what each case proves and where its data comes from. A one-line summary is not a header. `native/plugin.c` and
  `manifest/manifest.go` are the models.
- In Go the header is separated from `package` by a blank line, so it stays out of the package comment; a package of
  several files keeps its package comment, an overview with a line per file, in `doc.go`; in a package of one file
  the package comment is the header.
- Comments elsewhere carry facts the header does not already give: a constraint, an ordering, the reason a branch
  exists, how a fact is known. Never restate the code or repeat the header.
- `make test` is the gate.
