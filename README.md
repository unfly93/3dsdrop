# 3DSDrop

[![Platform: Nintendo 3DS](https://img.shields.io/badge/Platform-Nintendo%203DS-red.svg)](#installation)
[![Build & Release](https://github.com/unfly93/3dsdrop/actions/workflows/release.yml/badge.svg)](https://github.com/unfly93/3dsdrop/actions/workflows/release.yml)
[![Latest Release](https://img.shields.io/github/v/release/unfly93/3dsdrop?include_prereleases&label=Release)](https://github.com/unfly93/3dsdrop/releases)
[![i18n: ctr-i18n](https://img.shields.io/badge/i18n-ctr--i18n-blue.svg)](https://github.com/unfly93/ctr-i18n)

**All-in-One Nintendo 3DS Wireless Transfer & High-Speed CIA Installer (`.3dsx` / `.cia`).**

[English](README.md) | [简体中文](README_zh.md)

---

## Overview

**3DSDrop** combines four wireless and local file-management workflows into one lightweight Nintendo 3DS homebrew application, built around a shared asynchronous ring-buffer transfer engine, Fusion Pixel 12px CJK/Latin bitmap rendering, and [`ctr-i18n`](https://github.com/unfly93/ctr-i18n) multilingual support.

### 4 Built-in Modes

| # | Mode | Protocol / Port | Highlights |
| --- | --- | --- | --- |
| **1** | **LocalSend Receiver** | LocalSend v2 (`TCP/UDP :53317`) | LAN auto-discovery via multicast/broadcast; save files directly to custom SD directories or stream-install `.cia` files on the fly without extra SD space. |
| **2** | **Web File Server** | HTTP (`TCP :8080`) | Modern browser-based SD card manager (`http://<3DS-IP>:8080/`): drag-and-drop file/folder upload, list/grid views, sort/search, cut/paste/rename/delete, right-click menu, and one-click `.cia` install vs. save prompt. |
| **3** | **Local CIA Installer** | Local SDMC (`FSUSER` / `AM`) | Browse SD card directories, install or install-and-delete `.cia` files, delete files/folders, New 3DS Core 2 background prefetch ring, and automatic Seed import. |
| **4** | **CIA Bridge Receiver** | FBI / CIA Bridge (`TCP :5000`, `UDP :5001`) | Compatible with PC push tools; supports optional HTTP `gzip`/`deflate` (`zlib`) streaming decompression with configurable compression level and buffer sizes. |

---

## Key Features

- **Asynchronous Ring-Buffer Transfer Engine**: Decouples network receive and SD/AM writes via configurable slot queues (`0` direct mode or `2`–`32` slots) and contiguous batch writes (`512K`–`4M`), with automatic OOM fallback and concise degradation reports.
- **Tuned Local CIA Installation**: Supports `128K`–`2M` block sizes, double buffering, New 3DS Core 2 background prefetch (`1`–`2` slots), shared FS priority presets, UI refresh throttling (`1s` / `No Refresh`), sleep prevention during installation, and optional ARM11 tick profiling (`Tick Debug`).
- **Automatic Seed Import**: Checks offline `sdmc:/fbi/seed/<TitleID>.dat` first for zero-wait imports, then falls back to Nintendo CDN when Wi-Fi is connected for standard `00040000` titles.
- **Custom Save Directory Manager**: Press `X` in LocalSend or CIA Bridge mode to manage up to 16 preset save paths, add paths via `swkbd`, reorder with `L`/`R`, or delete entries.
- **Multilingual 3DS & Web UI**:
  - 3DS UI powered by [`ctr-i18n`](https://github.com/unfly93/ctr-i18n) with built-in **English** and **简体中文**, auto-detecting the 3DS system language (`Auto`) and supporting live switching in **Settings → Language**.
  - Drop community translation packs (`<lang>.json`, e.g., `ja.json`, `zh-TW.json`, `fr.json`) into `sdmc:/3ds/3dsdrop/lang/` for hot-override discovery with runtime ARM32 `printf` format validation.
  - Web UI includes built-in `English` / `简体中文` localization, a toolbar language switcher, and automatic sync with the console's active language via `/api/info`.

---

## Installation

Download the latest release (or pre-release) from [GitHub Releases](https://github.com/unfly93/3dsdrop/releases):

- **`.cia` (Recommended)**: Install `3dsdrop.cia` via FBI or another CIA installer to launch directly from the HOME Menu.
- **`.3dsx`**: Copy `3dsdrop.3dsx` to `sdmc:/3ds/3dsdrop/3dsdrop.3dsx` and launch from Homebrew Launcher.

---

## Controls

### Home Dashboard
| Input | Action |
| --- | --- |
| `Up` / `Down` or Touch | Select mode (`LocalSend` / `Web` / `Local CIA` / `CIA Bridge`) |
| `A` or Tap card | Enter selected mode |
| `SELECT` | Open **Settings & Performance** |
| `START` | Exit 3DSDrop |

### Transfer Modes (LocalSend / Web / CIA Bridge)
| Input | Action |
| --- | --- |
| `X` | Open Custom Directory Manager *(LocalSend & CIA Bridge)* |
| `Y` | Toggle `.cia` mode: `Auto-Install` / `Save Only` *(LocalSend & CIA Bridge)* |
| `SELECT` | Open Settings (when idle) |
| `B` | Cancel active transfer, or return to Home when idle |
| `START` | Return to Home |

### Local CIA Installer
| Input | Action |
| --- | --- |
| `Up` / `Down` | Move cursor (hold for repeat) |
| `L` / `R` | Page up / down (10 items) |
| `A` | Open folder or install `.cia` |
| `X` | Install and delete `.cia` |
| `Y` | Delete selected file or folder (recursive) |
| `SELECT` | Open Settings |
| `B` | Parent directory / return to Home (hold `B` during install to cancel) |
| `START` | Return to Home |

### Settings & Performance (`SELECT`)
| Input | Action |
| --- | --- |
| `L` / `R` | Switch tab (`General & Local` / `Network`) |
| `Up` / `Down` | Select option |
| `Left` / `Right` | Change value (Language previews immediately) |
| `Y` | Reset to hardware-recommended defaults (New 3DS / Old 3DS) |
| `A` | Save settings without exiting |
| `B` / `SELECT` | Return (unsaved changes are reverted) |

---

## Configuration & SD Card Paths

| Path | Purpose |
| --- | --- |
| `sdmc:/LocalSend` | Default save directory |
| `sdmc:/3ds/localsend3ds_cfg.txt` | Persistent app settings (language, buffer sizes, slots, zlib, debug) |
| `sdmc:/3ds/localsend3ds_dir.txt` | Currently selected default save directory |
| `sdmc:/3ds/localsend3ds_dirs.txt` | Custom directory preset list |
| `sdmc:/3ds/3dsdrop/lang/*.json` | Optional community language packs / hot overrides for `ctr-i18n` |
| `sdmc:/fbi/seed/<TitleID>.dat` | Optional offline 16-byte CIA seed files |

---

## Contributing Translations

1. Copy [`locales/en.json`](locales/en.json) as `<bcp47-code>.json` (for example `ja.json`, `zh-TW.json`, or `fr.json`).
2. Keep `"LANG_NATIVE_NAME"` set to the native language name (e.g., `"日本語"`, `"繁體中文"`, `"Français"`).
3. Preserve all `printf` placeholders (`%s`, `%d`, `%.2f`, `%08lX`, etc.) — `ctr-i18n` validates ARM32 format compatibility both at build time and at runtime.
4. Test directly on hardware by placing the file in `sdmc:/3ds/3dsdrop/lang/<code>.json` (no recompilation needed), or validate locally with:

```bash
make check-i18n
```

---

## Building from Source

### Prerequisites

- [devkitPro / devkitARM](https://devkitpro.org/) with `libctru`
- 3DS portlibs: `3ds-zlib`, `3ds-curl`, `3ds-mbedtls`, `3ds-jansson`
- `python3` (for `ctr-i18n` code generation and validation)
- Optional (for `.cia` packaging): `makerom` and `bannertool` in `PATH`

### Build Commands

```bash
git clone --recursive https://github.com/unfly93/3dsdrop.git
cd 3dsdrop

# Validate locale JSON files and printf placeholders
make check-i18n

# Build output/3dsdrop.3dsx and output/3dsdrop.cia
make
```

If you already cloned without `--recursive`, initialize the `ctr-i18n` submodule first:

```bash
git submodule update --init --recursive
```

---

## Credits

- [Steveice10/FBI](https://github.com/Steveice10/FBI) — CIA installation & seed import references (MIT License)
- [tinaut1986/NSA](https://github.com/tinaut1986/NSA) — Web file manager UI inspiration & icon sprite foundation (MIT License)
- [TakWolf/fusion-pixel-font](https://github.com/TakWolf/fusion-pixel-font) — Fusion Pixel 12px bitmap font (SIL OFL 1.1)
- [unfly93/ctr-i18n](https://github.com/unfly93/ctr-i18n) — Lightweight Nintendo 3DS C11 internationalization library (MIT License)
