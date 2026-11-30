<p align="center"><img src=".github/assets/banner.svg" alt="Watch Dogs Mod Manager by wrenchcore" width="100%"></p>

# Watch Dogs Mod Manager

<p><strong>A mods folder for Watch Dogs, Watch Dogs 2 and Watch Dogs: Legion on PC.</strong></p>
<p>Drop each mod into its own folder and start the game. No merging archives by hand, no overwritten game files, and a mod turns off with one character in its folder's name.</p>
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

## Features

- **One folder per mod.** Archive mods (`.fat` and `.dat`) work as they are; put them side by side and the manager combines them at every launch.
- **Your game stays recoverable.** Mods go into one patch archive the game reads (see [What it changes](#what-it-changes)). Remove every mod and the game is as installed after the next launch.
- **Load order you control.** Folders load in alphabetical order, so a number prefix such as `10_` or `20_` decides which mod wins when two change the same file.
- **Fast starts.** When nothing in `mods` changed since the last launch, the game starts without rebuilding anything.
- **A log that says why.** `mods\modmanager.log` lists every mod loaded, skipped or refused, with the reason.
- **Mods with programs.** Mods made with Wrenchcore SDK run their own program next to the game, start and stop with it, and restart when you update them.

## Install

Download `WDModManager-setup.exe` from [Releases](https://github.com/wrenchcore/modmanager/releases/latest) and run it. It lists the Watch Dogs games your launchers installed; tick each one to install into. A game it does not find can be chosen by its folder, the one that holds `bin` and `data_win64`. Each game gets its own entry in Windows' list of installed apps.

Then start the game once. The manager creates the `mods` folder.

<details>
<summary>Install from the archive instead</summary>

Unpack `bin` from `WDModManager.zip` into the game's folder. It adds to `bin`:

- `WDModManager.asi`: the mod manager, which finds out which game it runs in;
- `dinput8.dll`: [Ultimate ASI Loader](https://github.com/ThirteenAG/Ultimate-ASI-Loader), which loads the mod manager. If another mod already brought one, keep yours.

`WDModManager-LICENSES.txt` beside `bin` holds the licenses of the mod manager and the libraries built into it.

</details>

Works with the PC versions of the games, on Windows and under Wine.

## Add a mod

Put each mod into its own folder inside `mods`:

```
Watch_Dogs2
└── mods
    ├── 10_better_cars
    │   ├── patch3.fat
    │   └── patch3.dat
    └── TrafficTweaks
        ├── mod.json
        ├── TrafficTweaks.exe
        ├── game.fat
        └── game.dat
```

- **An archive mod** is its `.fat` and `.dat` files with the same name, packed for your game. Every such pair in the folder is loaded. An archive made for another game stops the game files of every mod from loading until it is removed (see [Troubleshooting](#troubleshooting)).
- **A mod made with Wrenchcore SDK** has a `mod.json`. Only its `game.fat` and `game.dat` are loaded, and its program `<id>.exe` starts with the game. These mods need Wrenchcore SDK installed too.

Restart the game after adding, removing or changing a mod's game files. A mod's program starts within seconds, even while the game runs.

When two mods change the same game file, the one loaded later wins. Two mods that edit different parts of one file do not combine: only the later version of that file is used.

## Turn a mod off

Put `!` at the start of the mod's folder name, such as `!10_better_cars`. Its program stops within a second; its game files leave at the next launch. Remove the `!` to turn the mod back on.

An empty file named `disabled` in the mod's folder turns it off the same way, without renaming the folder.

## Troubleshooting

Open `mods\modmanager.log` first. Each launch rewrites it: what loads and in which order, what is turned off and why the rest is not loaded, what happened to the game files, then each program started or stopped and each mod turned on or off while the game runs, with its time.

```
WDModManager 0.1.0 - Watch Dogs 2 - 2026-11-30 00:36:40
Wrenchcore SDK 0.1.0

Mods: 3 loaded, 1 turned off, 1 not loaded
  Loaded, in this order; where two mods change the same file, the later one wins:
    1. Traffic Tweaks                 1.2.0, game files, program   mods\TrafficTweaks
    2. 10_better_cars                 1 archive                    mods\10_better_cars
  ...

Game files: rebuilt patch3 from 3 archives: 1520 files, 4 of them replaced by a later mod, 6.4 MiB of mods.

00:36:41  TrafficTweaks started
```

| The log says | What to do |
| --- | --- |
| `... has no .dat file of the same name beside it` | Copy the mod again with both its `.fat` and `.dat` files. |
| `needs Wrenchcore SDK ..., which is not installed` | Install Wrenchcore SDK. |
| `needs Wrenchcore SDK, which runs only in Watch Dogs 2` | The mod is made for Watch Dogs 2. |
| `mod.json: sdk: made for Wrenchcore SDK ...` | Update Wrenchcore SDK to the version the mod names. |
| `needs <other>, which is not installed` | Install the mod it names. |
| `id ... is also used by` | Two folders hold the same mod. Keep one. |
| `its .exe does not run: a program needs mod.json` | The mod is incomplete or not meant for this manager; its archives still load. |
| `not a Watch Dogs 2 .fat file` | The archive was made for another game; remove the mod, and the others load again. |

If the game shows **Mods from the mods folder could not be loaded**, the message names the mod at fault. Watch Dogs 2 then starts with the mods of the last successful launch; Watch Dogs and Legion start without mods.

A mod's program writes its output to `<id>.log` in its folder.

## What it changes

At each launch the manager combines all mods into one patch archive in `data_win64`. When nothing in `mods` changed since the last launch, it skips this step.

| Game | Archive | How |
| --- | --- | --- |
| Watch Dogs 2 | `patch3` | An archive of its own, which the game reads after its patches. A `patch3` installed earlier by hand is moved into `mods\patch3_previous` and keeps working as a mod. |
| Watch Dogs | `patch1` | The game reads no archive of its own for mods, so they go into its last patch. |
| Watch Dogs: Legion | `patch` | As in Watch Dogs. |

In Watch Dogs and Legion the manager keeps the game's index as `<archive>.original.fat` and appends the mods' data to the end of the game's `.dat`; the game's own bytes stay as they are. The uninstaller, or a launch without mods, puts both files back as installed. When the game's launcher updates or repairs these files, the manager takes the new ones as the original at the next launch. A file check in the launcher sees the changed `.dat` while mods are installed and downloads it again, which for Legion's `patch.dat` is about 18 GB.

## Uninstall

Uninstall **Watch Dogs Mod Manager for** the game in Windows' list of installed apps. It removes the manager and its files in `data_win64`, and in Watch Dogs and Legion puts the game's archive back as installed. `dinput8.dll` stays in `bin`, since other mods may use it.

After an install from the archive, in Watch Dogs and Legion first move every mod out of `mods` and start the game once, so the manager puts the game's archive back. Then delete `WDModManager.asi` from `bin`, `dinput8.dll` unless other mods use it, and the manager's files in `data_win64`: `patch3.fat`, `patch3.dat` and `patch3.modmanager` in Watch Dogs 2, `<archive>.original.fat` and `<archive>.modmanager` in the other games. With Wrenchcore SDK installed, also delete `modmanager-bus.log` from `bin\WD2WrenchcoreSDK`.

Your `mods` folder stays; delete it too if you no longer need it.

## For mod authors

### mod.json

```json
{ "id": "TrafficTweaks", "name": "Traffic Tweaks", "version": "1.2.0", "sdk": "0.1", "dependencies": ["CityLights"] }
```

| Field | Rule |
| --- | --- |
| `id` | 1 to 64 letters, digits, `_` or `-`; compared without case. Names the program, `<id>.exe`. |
| `name` | What players read; not empty. |
| `version` | `MAJOR.MINOR.PATCH`. |
| `sdk` | `MAJOR.MINOR` of the Wrenchcore SDK the mod was built for. It runs on an SDK with the same major and an equal or later minor. |
| `dependencies` | Optional: ids of mods that must load first. |

A mod loads after the mods it needs. The manager refuses a mod whose `mod.json` is broken, that needs an SDK that is missing or too old, whose id another folder uses too, or that needs a mod that is missing, refused or needs it back.

### The program

`<id>.exe` starts with the game in the mod's folder, with the game's folder in `WDMODMANAGER_GAME_DIR`. Its output goes to `<id>.log`, and it is closed when the game exits. A program whose file is replaced restarts with the new build; one that exits with code 75 starts again within a second, its log kept.

### Go packages

| Package | What it holds |
| --- | --- |
| [`bus`](bus) | The bus's protocol: a connection to the router (`New`, `Serve`, `Call`, `Stream`, `Publish`, `Subscribe`) and the router's side (`Router`, `Listen`), whose program Wrenchcore SDK ships; [`bus/native`](bus/native) is the connection in C. |
| [`modmanager`](modmanager.go) | A client of the `modmanager` service: `List` and `SetEnabled`. |
| [`manifest`](manifest) | Reads, checks and writes `mod.json` with the same rules as the plugin; both pass [`manifest/testdata/manifests.json`](manifest/testdata/manifests.json). |
| [`pipe`](pipe) | Opens Windows named pipes the way Wine lets them be opened. |

## Build from source

You need Go 1.27, [Zig](https://ziglang.org) for the Windows build, a C compiler with AddressSanitizer for the native tests and [NSIS](https://nsis.sourceforge.io) (`makensis`) for the installer.

```sh
git clone https://github.com/wrenchcore/modmanager.git
cd modmanager
make deps        # cJSON and MPack into third_party (or VENDOR=<folder>)
make             # build/WDModManager.asi
make test        # formatting, vet and the Go and C tests
make dist        # build/dist/WDModManager-setup.exe and WDModManager.zip, for every game
make dev GAME_DIR=<game folder>   # install, with the game closed
```

`make bus` builds `build/bus.a`, the C side of the bus with MPack, for other plugins in the game.

## Credits

- The archive format follows [Gibbed.Disrupt](https://github.com/gibbed/Gibbed.Disrupt).
- [cJSON](https://github.com/DaveGamble/cJSON) and [MPack](https://github.com/ludocode/mpack), both MIT, are built into the plugin. Their licenses and the loader's ship with every release.
- [Ultimate ASI Loader](https://github.com/ThirteenAG/Ultimate-ASI-Loader) loads it into the game.

## License

Watch Dogs Mod Manager is free software under the [MIT License](LICENSE).
