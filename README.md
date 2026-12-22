# RetroTile

A native PlayStation 5 homebrew app (`PPSA99940`) that creates, customizes, and
manages PS5 Home Screen **game tiles** (forwarders) for retro emulators and game
streaming apps — right on the console or from your browser via the built-in Web
Dashboard.

Built on top of [ps5-forwarder-manager](https://github.com/heydemoura/ps5-forwarder-manager)
and the [PS5 Forwarder Format](https://github.com/heydemoura/ps5-forwarder-format).

![PS5 Home Screen tile with logo, tagline, badge, and native Trophy Card](docs/screenshots/ps5_home.png)

<details>
<summary>More screenshots (6)</summary>

| | |
| --- | --- |
| ![RetroTile Home](docs/screenshots/retrotile_home.png) | ![Pick a system and game](docs/screenshots/pick_a_game.png) |
| ![Create or edit a tile](docs/screenshots/create_tile.png) | ![SteamGridDB artwork search](docs/screenshots/search_background.png) |
| ![RetroTile Web Dashboard (port 9096)](docs/screenshots/web_ui.png) | ![Native PS5 Trophy List via ps5-retro-trophies](docs/screenshots/trophies.png) |

</details>

## What it does

- **Direct-Launch PS5 Home Screen Tiles**: Creates and edits tiles in
  `/data/homebrew` with a resident `tile-daemon` and `tile-launcher` so games
  launch directly into their target emulator with ROM path and launch arguments.
- **Built-in Web Dashboard**: Runs an embedded HTTP server on the console
  (`http://<PS5-IP>:9096`) so you can browse, create, and edit tiles, upload
  art/music, and manage metadata from a PC or phone with live UI sync.
- **SteamGridDB Artwork & Logos**: Search and download icons (512×512 PNG),
  backgrounds (3840×2160 BC7 DDS for `pic0`/`pic1`), and transparent Home Screen
  logos (`logo.png`), or pick local image files from the console filesystem.
- **Home Screen Metadata & `app.db` Sync**: Syncs transparent tile logos and
  short game taglines/descriptions directly into the PS5 Home Screen database
  (`app.db`), with automatic ShellUI refresh on exit so changes appear
  immediately.
- **Platform Corner Badges**: Automatically stamps system badges (PS1, PS2,
  Switch, Switch 2, Xbox 360, GameCube, Wii, Dreamcast, Saturn, SNES, etc.) onto
  tile icons, with a per-tile badge picker to override or disable.
- **Native PS5 Background Music (`snd0.at9`)**: Search and preview game
  soundtracks from **Archive.org** and **YouTube**, or pick local MP3/WAV/AT9
  files, then encode natively on PS5 via `libSceAt9Enc` (`at9-enc.elf`) with
  custom start offset, fade-in/out, and loudness normalization.
- **RetroAchievements & PS5 Trophy2 Integration**: Auto-detects RetroAchievements
  credentials from installed emulators (or configure in Settings) and generates
  native PS5 `trophy2.ucp` trophy packs for your tiles.
- **Automatic Game Library Scanners**: Detects installed ROMs, covers, and game
  titles across supported emulators without manual path typing, plus a full
  filesystem browser fallback.

## Supported Emulators & Apps

| Emulator / App | Title ID | Platforms |
| --- | --- | --- |
| **ProsperoEden** (+ Mirror) | `PPSA99008` / `PPSA99016` | Nintendo Switch |
| **PS5-ECAM / PlayTendoh** | `PPSA99360` | Nintendo Switch, Wii U, 3DS, DS |
| **Mariachii** | `PPSA99021` | Nintendo Switch 2 (`.nup` / `.nro`) |
| **Porpoise** | `PPSA99764` | GameCube, Wii |
| **PS5SX2** | `PPSA99203` | PlayStation 2 |
| **Crux2** | `PPSA99249` | PlayStation 2 |
| **PS5X360** | `PPSA50011` | Xbox 360 |
| **TrinityX360** | `PPSA83600` | Xbox 360 |
| **PX360** | `PPSA50360` | Xbox 360 |
| **XPS360** | `PPSA93442` | Xbox 360 (Xenia Edge) |
| **SwanStationPS5** | `PPSA98510` | PlayStation 1 |
| **PSSwanStation** | `PPSA99248` | PlayStation 1 |
| **PSFlyCast** | `PPSA99247` | Dreamcast, NAOMI, Atomiswave |
| **YmirStation** | `PPSA98642` | Sega Saturn |
| **CycleStation** | `PPSA98646` | SNES / Super Famicom |
| **TurboStation** | `PPSA98643` | PC Engine / TurboGrafx-16 / CD |
| **MegaStation** | `PPSA98645` | Mega Drive / Genesis, Sega CD, 32X |
| **RedStation** | `PPSA98647` | Virtual Boy |
| **Snes9x PS5** | `PPSA99922` | SNES / Super Famicom |
| **Genesis Plus GX PS5** | `PPSA99921` | Mega Drive / Genesis, Sega CD, SMS, Game Gear |
| **FBNeo PS5** | `PPSA99924` | Arcade (FinalBurn Neo) |
| **Beetle PCE PS5** | `PPSA99925` | PC Engine / TurboGrafx-16 / CD |
| **Stella PS5** | `PPSA99927` | Atari 2600, 5200, 7800, Lynx |
| **RetroArch** | `PPSA99169` | Multi-system (all installed cores & playlists) |
| **ProsperoLight** | `PPSA99002` | PC Game Streaming (Moonlight / Sunshine) |
| **Generic Target** | Any `PPSAxxxxx` | Any installed PS5 app with custom launch arguments |

## Companion Payloads

RetroTile works standalone, and integrates seamlessly with two optional
standalone PS5 payloads for enhanced Home Screen visuals and native trophies:

- **[ps5-badge-loader](https://github.com/natkokrasevac/ps5-badge-loader)** —
  Injects into `SceShellUI` to overlay each tile's `badge.png` (configured via
  RetroTile's per-tile badge picker) directly on the PS5 Home Screen without
  permanently altering `icon0.png`.
- **[ps5-retro-trophies](https://github.com/natkokrasevac/ps5-retro-trophies)** —
  Hooks `libSceNpTrophy2` in `SceShellUI` to display RetroTile's generated
  RetroAchievements trophy packs (`NPWR8xxxx_00` / `trophy2.ucp`) as native PS5
  Trophy Cards and Trophy Lists. Automatically syncs newly unlocked achievements
  when you exit a game, fires native PS5 trophy popups + chime, and shares
  `trophy-cards.json` with RetroTile and `ps5-badge-loader` out of the box.

## Install

1. Download `PPSA99940.zip` from the latest
   [release](https://github.com/natkokrasevac/RetroTile/releases).
2. Unzip it and copy the `PPSA99940` folder to `/data/homebrew/` on the console
   (for example over FTP).
3. Let [ShadowMountPlus](https://github.com/drakmor/ShadowMountPlus) register
   it, then launch **RetroTile** from the PS5 Home Screen.

To update, replace `/data/homebrew/PPSA99940` with the new release folder. Your
existing tiles live in their own folders and are preserved.

## Requirements on the console

- A jailbroken PS5 with `elfldr` listening on port `9021`.
- [ShadowMountPlus](https://github.com/drakmor/ShadowMountPlus) to register the
  generated tiles.

Nothing else needs to be loaded manually for RetroTile to reach `/data/homebrew`.
At launch it first checks for an already-running Lapy daemon; otherwise it sends
its bundled one-shot helper (`lapy.elf` from
[PS5-Lapy-JB-Daemon](https://github.com/ArkSama/PS5-Lapy-JB-Daemon)) to `elfldr`
to lift only this app out of its sandbox.

## Building

This repository is built on the
[ps5-native-app-boilerplate](https://github.com/blackbearreloaded/ps5-native-app-boilerplate)
with the [ps5-homebrew-ui](https://github.com/blackbearreloaded/ps5-homebrew-ui)
OpenGL kit. From a Linux or WSL host with Clang 18, lld, Make, Ninja, and
Python 3:

```bash
git submodule update --init        # PS5 Forwarder Format (or clone with --recursive)
make                               # fetches SDK, ps5-opengl & PacBrew deps, then builds
make deploy PS5_HOST=<ip>          # uploads dist/PPSA99940/ to /data/homebrew over FTP
```

SteamGridDB search requires an API key at build time: set `STEAMGRIDDB_API_KEY`
in `.env` (see `.env.example`) or your environment. Without a key the app still
works using local image files.

## Layout

| Path | What |
| --- | --- |
| `src/main.cpp` | Entry point: elevation, migration, launcher startup, and frame loop |
| `src/app/` | App state, settings, and screens (home, edit, art, SteamGridDB, music search, settings) |
| `src/fwd/` | Forwarder model, emulator library scanners, on-disk store, `app.db` sync, and image encoders |
| `src/net/` | libcurl HTTP/streaming client, SteamGridDB, Archive.org, YouTube, game descriptions, and AT9 conversion |
| `src/ra/` | RetroAchievements API client and emulator credential auto-detection |
| `src/trophy2/` | PS5 `trophy2.ucp` trophy pack builder |
| `src/web/` | Embedded HTTP Web Dashboard server and UI |
| `tools/direct-forwarder/` | Direct-launch tile `eboot.bin` and resident `tile-daemon` |
| `tools/at9-helper/` | Native PS5 `at9-enc.elf` ATRAC9 encoder helper |
| `assets/tile-template/` | Prebuilt direct-launch tile `eboot.bin` |
| `assets/badges/` | Bundled platform corner badge PNGs |

## Acknowledgements

RetroTile is based on
[ps5-forwarder-manager](https://github.com/heydemoura/ps5-forwarder-manager) by
**heydemoura** and the original
[ps5-forwarder.mph.am](https://ps5-forwarder.mph.am/) by **Martin Pham**.

Thanks to **ArkSama / Team PHU** and
[mpereiraesaa](https://github.com/mpereiraesaa/PS5-Lapy-JB-Daemon) for Lapy, and
to the authors of [ShadowMountPlus](https://github.com/drakmor/ShadowMountPlus),
[SteamGridDB](https://www.steamgriddb.com/),
[RetroAchievements](https://retroachievements.org/),
[ps5-native-app-boilerplate](https://github.com/blackbearreloaded/ps5-native-app-boilerplate),
and the [PS5 payload SDK](https://github.com/ps5-payload-dev/sdk).

Licensed GPL-3.0-or-later. See [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
