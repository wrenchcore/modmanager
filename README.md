<p align="center"><img src=".github/assets/banner.svg" alt="Watch Dogs Mod Manager by wrenchcore" width="100%"></p>

# Watch Dogs Mod Manager

<p><strong>A mods folder for Watch Dogs 2 on PC.</strong></p>
<p>Drop mods into the mods folder and start the game. No merging archives by hand, no overwritten game files, and a mod turns off with one character in its name.</p>
<p>
  <a href="https://github.com/wrenchcore/modmanager/releases/latest"><img src="https://img.shields.io/github/v/release/wrenchcore/modmanager?logo=github&amp;color=blue" alt="Latest release"></a>
  <a href="go.mod"><img src="https://img.shields.io/github/go-mod/go-version/wrenchcore/modmanager?logo=go&amp;logoColor=white" alt="Go version"></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-MIT-blue.svg" alt="MIT license"></a>
</p>
<p>
  <a href="#install">Install</a> ·
  <a href="#add-a-mod">Add a mod</a> ·
  <a href="#turn-a-mod-off">Turn a mod off</a> ·
  <a href="#troubleshooting">Troubleshooting</a> ·
  <a href="#for-mod-authors">For mod authors</a> ·
  <a href="#build-from-source">Build from source</a> ·
  <a href="CONTRIBUTING.md">Contributing</a>
</p>

> [!IMPORTANT]
> Watch Dogs Mod Manager is an unofficial, fan-made tool. It is not affiliated with, endorsed, sponsored or approved by Ubisoft Entertainment. Watch Dogs and Ubisoft are trademarks of Ubisoft Entertainment in the US and/or other countries. No game files are included; you need your own copy of the game.

> [!WARNING]
> Only Watch Dogs 2 is tested. Support for Watch Dogs and Watch Dogs: Legion is a work in progress.

## Features

- **One file per mod.** A mod made with Wrenchcore SDK is one `.wcmod` file, kept anywhere in `mods`, in folders as you like. Archive mods (`.fat` and `.dat`) work as they are, each in a folder of its own; the manager combines them at every launch.
- **Your game stays recoverable.** Mods go into one patch archive the game reads (see [What it changes](#what-it-changes)). Remove every mod and the game is as installed after the next launch.
- **Load order you control.** Mods load in alphabetical order of their paths, after the mods they need, so a number prefix such as `10_` or `20_` decides which mod wins when two change the same file.
- **Fast starts.** When nothing in `mods` changed since the last launch, the game starts without rebuilding anything.
- **A log that says why.** `mods\modmanager.log` lists every mod loaded, skipped or refused, with the reason.
- **Mods with code.** A mod made with Wrenchcore SDK may bring code, which the SDK runs in a sandbox beside the game. It starts while the game runs, and again when you update the mod.

## Install

Download `WDModManager-setup.exe` from [Releases](https://github.com/wrenchcore/modmanager/releases/latest) and run it. It finds Watch Dogs 2 where your launcher installed it; if it does not, choose the game's folder, the one that holds `bin` and `data_win64`. The game gets its own entry in Windows' list of installed apps.

Then start the game once. The manager creates the `mods` folder.

<details>
<summary>Install from the archive instead</summary>

Unpack `bin` from `WDModManager.zip` into the game's folder. It adds to `bin`:

- `WDModManager.asi`: the mod manager, which finds out which game it runs in;
- `dinput8.dll`: [Ultimate ASI Loader](https://github.com/ThirteenAG/Ultimate-ASI-Loader), which loads the mod manager. If another mod already brought one, keep yours.

`WDModManager-LICENSES.txt` beside `bin` holds the licenses of the mod manager and the libraries built into it.

</details>

Works with the PC version of the game, on Windows and under Wine.

## Add a mod

Put the mods inside `mods`:

```
Watch_Dogs2
└── mods
    ├── 10_better_cars
    │   ├── patch3.fat
    │   └── patch3.dat
    ├── TrafficTweaks.wcmod
    └── tools
        └── Trainer.wcmod
```

- **A mod made with Wrenchcore SDK** is one `.wcmod` file. Keep it anywhere in `mods`, in folders as you like. It may bring game files, code, or both. A mod with code needs Wrenchcore SDK installed; one with only game files does not.
- **An archive mod** is its `.fat` and `.dat` files with the same name, packed for your game, in a folder of its own. Every such pair in the folder is loaded. An archive made for another game stops the game files of every mod from loading until it is removed (see [Troubleshooting](#troubleshooting)).

Restart the game after adding, removing or changing a mod's game files. A mod's code starts within seconds, even while the game runs.

A mod's `.exe` or `.dll` never runs: mods run only as the code in their `.wcmod`.

When two mods change the same game file, the one loaded later wins. Two mods that edit different parts of one file do not combine: only the later version of that file is used.

## Turn a mod off

Put `!` at the start of the mod's name, such as `!TrafficTweaks.wcmod` or `!10_better_cars`. A `!` in front of a folder turns off every mod inside it. The mod's code stops within a second; its game files leave at the next launch. Remove the `!` to turn the mod back on.

An empty file named `disabled` in an archive mod's folder turns it off the same way, without renaming the folder.

## Troubleshooting

Open `mods\modmanager.log` first. Each launch rewrites it: what loads and in which order, what is turned off and why the rest is not loaded, what happened to the game files, then each mod turned on or off while the game runs, with its time.

```
WDModManager 0.1.0 - Watch Dogs 2 - 2026-11-30 00:36:40
Wrenchcore SDK 0.1.0

Mods: 3 loaded, 1 turned off, 1 not loaded
  Loaded, in this order; where two mods change the same file, the later one wins:
    1. 10_better_cars                 1 archive                    mods\10_better_cars
    2. Traffic Tweaks                 1.2.0, game files, code      mods\TrafficTweaks.wcmod
  ...

Game files: rebuilt patch3 from 3 archives: 1520 files, 4 of them replaced by a later mod, 6.4 MiB of mods.
```

| The log says | What to do |
| --- | --- |
| `... has no .dat file of the same name beside it` | Copy the mod again with both its `.fat` and `.dat` files. |
| `needs Wrenchcore SDK ..., which is not installed` | Install Wrenchcore SDK. |
| `mod.json: sdk: made for Wrenchcore SDK ...` | Update Wrenchcore SDK to the version the mod names. |
| `needs <other>, which is not installed` | Install the mod it names. |
| `id ... is also used by` | Two files hold the same mod. Keep one. |
| `its .exe does not run` | The mod is not meant for this manager; its archives still load. |
| `a mod of an older Wrenchcore SDK` | Get the mod again as a `.wcmod`. |
| `not part of a package` | The `.wcmod` holds a file it may not, such as an `.exe`; get the mod from its author again. |
| `not a Watch Dogs 2 .fat file` | The archive was made for another game; remove the mod, and the others load again. |

If the game shows **Mods from the mods folder could not be loaded**, the message names the mod at fault. The game then starts with the mods of the last successful launch.
## What it changes

At each launch the manager combines all mods into `data_win64\patch3.fat` and `patch3.dat`, an archive of its own, which the game reads after its patches. The game's own files are not touched. When nothing in `mods` changed since the last launch, it skips this step.

A `patch3` installed earlier by hand is moved into `mods\patch3_previous` and keeps working as a mod.

## Uninstall

Uninstall **Watch Dogs Mod Manager for** the game in Windows' list of installed apps. It removes the manager and its files in `data_win64`. `dinput8.dll` stays in `bin`, since other mods may use it.

After an install from the archive, delete `WDModManager.asi` from `bin`, `dinput8.dll` unless other mods use it, and the manager's files in `data_win64`: `patch3.fat`, `patch3.dat` and `patch3.modmanager`. With Wrenchcore SDK installed, also delete `modmanager-bus.log` from `bin\WD2WrenchcoreSDK`.

Your `mods` folder stays; delete it too if you no longer need it.

## For mod authors

### The package

A mod made with Wrenchcore SDK is a ZIP named `<name>.wcmod`, which `wrenchcore wd2 mod build` writes. It holds `mod.json`, and `mod.wasm`, its code, or `game.fat` with `game.dat`, its game files, or both, and nothing else. The game files are stored uncompressed, so the manager reads them in place.

### mod.json

```json
{ "id": "TrafficTweaks", "name": "Traffic Tweaks", "version": "1.2.0", "sdk": "0.1", "dependencies": ["CityLights"] }
```

| Field | Rule |
| --- | --- |
| `id` | 1 to 64 letters, digits, `_` or `-`; compared without case. |
| `name` | What players read; not empty. |
| `version` | `MAJOR.MINOR.PATCH`. |
| `sdk` | `MAJOR.MINOR` of the Wrenchcore SDK the mod was built for. It runs on an SDK with the same major and an equal or later minor. |
| `dependencies` | Optional: ids of mods that must load first. |

A mod loads after the mods it needs. The manager refuses a mod whose `mod.json` is broken, that needs an SDK that is missing or too old, whose id another mod uses too, or that needs a mod that is missing, refused or needs it back.

### Go packages

| Package | What it holds |
| --- | --- |
| [`service`](service) | A client of the `modmanager` service on [the bus](https://github.com/wrenchcore/sdk/tree/HEAD/runtime/bus): `List`, `SetEnabled`, and `OnChanged` for the list the manager publishes whenever the mods change. |
| [`manifest`](manifest) | Reads, checks and writes `mod.json` with the same rules as the plugin; both pass [`manifest/testdata/manifests.json`](manifest/testdata/manifests.json). |
## Build from source

You need Go 1.27, [Zig](https://ziglang.org) for the Windows build, a C compiler with AddressSanitizer for the native tests and [NSIS](https://nsis.sourceforge.io) (`makensis`) for the installer.

```sh
git clone https://github.com/wrenchcore/modmanager.git
cd modmanager
make deps        # cJSON, MPack and miniz into third_party (or VENDOR=<folder>)
make             # build/WDModManager.asi
make test        # formatting, vet and the Go and C tests
make dist        # build/dist/WDModManager-setup.exe and WDModManager.zip, for every game
make dev GAME_DIR=<game folder>   # install, with the game closed
```

The build fetches two Go modules and compiles their C into the plugin: the bus's client from [Wrenchcore SDK's `runtime/bus`](https://github.com/wrenchcore/sdk/tree/HEAD/runtime/bus) at the commit `go.mod` requires, and the `.fat` reader from [github.com/wrenchcore/disrupt](https://github.com/wrenchcore/disrupt) at `DISRUPT_VERSION` in the `Makefile`.

## Credits

- The archive format follows [Gibbed.Disrupt](https://github.com/gibbed/Gibbed.Disrupt).
- [cJSON](https://github.com/DaveGamble/cJSON), [MPack](https://github.com/ludocode/mpack) and [miniz](https://github.com/richgel999/miniz), all MIT, are built into the plugin. Their licenses and the loader's ship with every release.
- [Ultimate ASI Loader](https://github.com/ThirteenAG/Ultimate-ASI-Loader) loads it into the game.

## License

Watch Dogs Mod Manager is free software under the [MIT License](LICENSE).
