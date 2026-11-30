# Security

Report a vulnerability privately through [GitHub Security Advisories](https://github.com/wrenchcore/modmanager/security/advisories/new). Do not open a public issue for it.

Say which version and game you use, what an attacker can do, and the steps that show it.

Fixes go into the latest release only.

## What counts

- A mod's `mod.json` or archive that makes the mod manager write outside the game's folder, run code it should not, or damage the game's own files.
- A call to the `modmanager` service that switches or touches anything outside a folder of the mods folder.
- The installer or uninstaller changing files outside the folders it names.

A mod that misbehaves by its own design is not a vulnerability of the mod manager: mods with programs run with the same rights as the game.
