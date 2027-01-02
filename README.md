![VI Ammo Capacity](img/header.png)

# VI Ammo Capacity

**Your ammunition. Your limits.**

A lightweight, standalone VISE plugin for **GTA VI Story Mode** that allows you to customize maximum ammunition carry limits for individual ammo types.

![GTA VI](https://img.shields.io/badge/GTA_VI-Story_Mode-8B5CF6?style=flat-square)
![Game Version](https://img.shields.io/badge/Game_Version-1.0.2.1-blue?style=flat-square)
[![Plugin Version](https://img.shields.io/github/v/release/Nereziel/vi-ammo-capacity?style=flat-square)](https://github.com/Nereziel/vi-ammo-capacity/releases/latest)
[![VISE](https://img.shields.io/badge/Requires-VISE_1.2.5+-orange?style=flat-square)](https://github.com/letilav0/VISE)

## Features

- **Native in-game settings** — configure all supported ammo limits directly in-game under **Pause → VISE Plugins → VI Ammo Capacity** using the official VISE native Settings API.
- **Runtime apply & automatic save** — changes take effect when the settings page closes, without restarting the game and are saved automatically to `vi-ammo-capacity.ini` while preserving your existing comments, formatting, and unknown entries.
- **Restore defaults** — reset individual ammo types or all limits to their original game defaults via native **Restore Default** / **Restore All** (setting an ammo value to `0` keeps the game default).
- **Custom ammunition capacity** — increase or decrease individual ammunition carry limits.
- **Inventory integration** — applies configured limits to matching inventory containers.
- **Lightweight design** — no per-tick callback, no background thread when the catalog hook is active, no polling while the settings menu is closed, single 144-byte lookup path.
- **Automatic initialization & persistence** — applies inventory limits synchronously on catalog activation (before save load) and automatically re-applies them if another mod resets or rebuilds the item container table.
- **Version validation** — checks the game build, hook signature, and VISE native Settings API before initialization.

## Showcase

![Native VISE Settings](img/native_vise_settings.png)

![Buy Ammo](img/buy_ammo.png)
![Weapon Wheel](img/weapon_wheel.png)

## Requirements

- GTA VI Story Mode **1.0.2.1**
- [VISE](https://github.com/letilav0/VISE) **1.2.5 or newer** ([Download](https://github.com/letilav0/VISE/releases/latest))

## Installation

1. Download the versioned Windows x64 ZIP from the [latest release](https://github.com/Nereziel/vi-ammo-capacity/releases/latest).
2. Extract `vi-ammo-capacity.asi` into your runner's `plugins/` directory.
3. Launch the game. If `vi-ammo-capacity.ini` is missing, the plugin creates it with the default settings automatically. A sample INI is also included in the ZIP.
4. Configure limits in-game via **Pause → VISE Plugins → VI Ammo Capacity**, or edit `vi-ammo-capacity.ini` directly.

When updating, replace only the ASI to keep your customized INI. The plugin preserves existing configuration when updating; in-game edits update only the relevant settings.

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
| Speargun | `speargun` | 20 |
| Flare Gun | `flare_gun` | 12 |
| Stun Gun | `stun_gun` | 24 |

All values can be individually customized in the `[ammo]` section of `vi-ammo-capacity.ini`.

## Configuration

### In-game settings (VISE 1.2.5+)

Open **Pause → VISE Plugins → VI Ammo Capacity** to toggle the plugin or adjust any supported ammo type while playing:

- Changes apply when the settings page closes (updating both the capacity hook and live inventory containers) and save automatically to `vi-ammo-capacity.ini` in the background.
- Existing comments, formatting, key ordering, and unknown sections/keys in your INI are preserved.
- Setting an ammo type to `0` keeps the original game default limit.
- Use native **Restore Default** to reset the focused ammo limit to its game default (`0`), or **Restore All** to restore **Enabled** (`true`) and every ammo limit to its game default.

### INI file

The plugin is configured through `vi-ammo-capacity.ini`.

| Setting | Default | Description |
| --- | --- | --- |
| `enabled` | `true` | Enables ammunition capacity overrides. |
| `in_game_menu` | `true` | Adds **VI Ammo Capacity** to **Pause → VISE Plugins** (requires VISE 1.2.5+). |
| `max_cap` | `9999` | Sets the maximum allowed configured capacity. |

Setting an ammunition type to `0` or omitting it from `[ammo]` retains its original game limit.

Edits made directly to `vi-ammo-capacity.ini` while the game is running are loaded on the next launch.

## Compatibility

**Build SDK:** VISE 1.2.6.

**Tested runner:** Darner **v2027.01.01.01**.

**VISE 1.2.6:** SDK build target; in-game validation of the native settings integration is pending.

Avoid using other plugins that modify ammunition carry limits simultaneously, as they may cause conflicts.

Compatible with wardrobe and catalog mods that rebuild the item table (such as **Leonida Outfitters** / `WardrobeStudioArchives.dll`) — configured limits are re-applied automatically.

## Credits

The ammunition carry limit hook RVA and byte signature were adapted from [Rushzel/rushzel-qol](https://github.com/Rushzel/rushzel-qol) (MIT licensed).