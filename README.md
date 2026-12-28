![VI Ammo Capacity](img/header.png)

# VI Ammo Capacity

**Your ammunition. Your limits.**

A lightweight, standalone VISE plugin for **GTA VI Story Mode** that allows you to customize maximum ammunition carry limits for individual ammo types.

![GTA VI](https://img.shields.io/badge/GTA_VI-Story_Mode-8B5CF6?style=flat-square)
![Game Version](https://img.shields.io/badge/Game_Version-1.0.2.1-blue?style=flat-square)
[![Plugin Version](https://img.shields.io/github/v/release/Nereziel/vi-ammo-capacity?style=flat-square)](https://github.com/Nereziel/vi-ammo-capacity/releases/latest)
[![VISE](https://img.shields.io/badge/Requires-VISE-orange?style=flat-square)](https://github.com/letilav0/VISE)

## Features

- **Custom ammunition capacity** — increase or decrease individual ammunition carry limits.
- **Inventory integration** — applies configured limits to matching inventory containers.
- **Lightweight design** — no per-tick callback, no locks, single 104-byte lookup array.
- **Automatic initialization** — applies inventory limits before save load, then stops the watcher thread (optional `auto_reapply` keeps watching for mod conflicts).
- **Version validation** — checks the game build and hook signature before initialization.

## Showcase

![Buy Ammo](img/buy_ammo.png)
![Weapon Wheel](img/weapon_wheel.png)

## Requirements

- GTA VI Story Mode **1.0.2.1**
- [VISE](https://github.com/letilav0/VISE) ([Download](https://github.com/letilav0/VISE/releases/latest))

## Installation

1. Download the versioned Windows x64 ZIP from the [latest release](https://github.com/Nereziel/vi-ammo-capacity/releases/latest).
2. Extract `vi-ammo-capacity.asi` into your runner's `plugins/` directory.
3. Launch the game. If `vi-ammo-capacity.ini` is missing, the plugin creates it with the default settings automatically. A sample INI is also included in the ZIP.
4. Adjust the configuration to your preferences and restart the game.

When updating, replace only the ASI to keep your customized INI. The plugin never overwrites an existing configuration.

## Supported Ammunition

The following ammunition types are included in the default configuration:

| Ammunition type | INI key | Default configured capacity |
| --- | --- | ---: |
| Pistol | `pistol` | 300 |
| Revolver | `revolver` | 200 |
| SMG | `smg` | 900 |
| Shotgun | `shotgun` | 200 |
| Rifle | `rifle` | 600 |
| Marksman Rifle | `marksman_rifle` | 180 |
| Sniper Rifle | `sniper_rifle` | 100 |
| Machine Gun | `machine_gun` | 800 |
| Small Game Rifle | `small_game_rifle` | 200 |
| Grenade Launcher | `grenade_launcher` | 24 |
| RPG | `rpg` | 10 |
| Grenade | `grenade` | 10 |
| Molotov | `molotov` | 10 |
| Sticky Bomb | `sticky_bomb` | 10 |
| Flashbang | `flashbang` | 10 |
| Speargun | `speargun` | 10 |
| Flare Gun | `flare_gun` | 6 |
| Stun Gun | `stun_gun` | 12 |

All values can be individually customized in the `[ammo]` section of `vi-ammo-capacity.ini`.

## Configuration

The plugin is configured through `vi-ammo-capacity.ini`.

| Setting | Default | Description |
| --- | --- | --- |
| `enabled` | `true` | Enables ammunition capacity overrides. |
| `patch_containers` | `true` | Applies configured limits to inventory containers. |
| `auto_reapply` | `false` | Checks once per second and re-applies limits if another mod resets or rebuilds the container table. |
| `max_cap` | `9999` | Sets the maximum allowed configured capacity. |

Ammunition types without a configured override retain their original limits.

**Restart the game after editing `vi-ammo-capacity.ini`** — changes are only loaded at startup.

> [!TIP]
> **Limits resetting or not working?** Set `auto_reapply = true` in `vi-ammo-capacity.ini` and restart the game. 

## Compatibility

**Build SDK:** VISE 1.2.0 (runtime testing on VISE 1.x pending).

**Tested with:** Vodka **0.9.2**, darner **v2026.12.25.01** and VISE **0.9.8**.

This plugin is intended for **Story Mode only**.

Avoid using other plugins that modify ammunition carry limits simultaneously, as they may cause conflicts.

If you use wardrobe or catalog mods that add items to shops and reset ammo limits (for example **Leonida Outfitters** / `WardrobeStudioArchives.dll`), set `auto_reapply = true` in `vi-ammo-capacity.ini`.

## Credits

The ammunition carry limit hook RVA and byte signature were adapted from [Rushzel/rushzel-qol](https://github.com/Rushzel/rushzel-qol) (MIT licensed).

---

Developed by **Nereziel**.
