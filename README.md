# 3DSDrop

[![Platform: Nintendo 3DS](https://img.shields.io/badge/Platform-Nintendo%203DS-red.svg)](#installation)
[![Build & Release](https://github.com/unfly93/3dsdrop/actions/workflows/release.yml/badge.svg)](https://github.com/unfly93/3dsdrop/actions/workflows/release.yml)
[![Latest Release](https://img.shields.io/github/v/release/unfly93/3dsdrop?include_prereleases&label=Release)](https://github.com/unfly93/3dsdrop/releases)
[![i18n: ctr-i18n](https://img.shields.io/badge/i18n-ctr--i18n-blue.svg)](https://github.com/unfly93/ctr-i18n)

**All-in-One Nintendo 3DS Wireless Transfer & High-Speed CIA Installer (`.3dsx` / `.cia`).**

[English](README.md) | [简体中文](README_zh.md)

---

## Overview

**3DSDrop v2.0** combines four wireless and local file-management workflows into a hardware-accelerated Nintendo 3DS homebrew workstation, powered by a **PICA200 `citro3d` 64 KiB dynamic glyph atlas** (Fusion Pixel 12px, 36,180 glyphs), a shared asynchronous ring-buffer transfer engine, and [`ctr-i18n`](https://github.com/unfly93/ctr-i18n) multilingual support.

### 4 Built-in Modes

| # | Mode | Protocol / Port | Highlights |
| --- | --- | --- | --- |
| **1** | **LocalSend Receiver** | LocalSend v2 (`TCP/UDP :53317`) | LAN auto-discovery via multicast/broadcast; save files atomically (`.part`) to custom SD directories, stream-install `.cia` files on the fly, receive text messages, and one-click pull-install `http(s)://...cia` URLs. |
| **2** | **Web File Server** | HTTP/1.1 Keep-Alive (`TCP :8080`) | Full remote workstation (`http://<3DS-IP>:8080/`) with on-screen QR code: live battery/SD status capsule, quick bookmarks (`/cias`, `/3ds`, `/luma/titles`, `/DCIM`), image preview, remote local-CIA install, remote settings & live logs drawers, critical system-path delete guardrail, and 256K downloads. |
| **3** | **Local CIA Installer** | Local SDMC (`FSUSER` / `AM`) | Dynamic directory list (up to 4,096 items), zero-deswizzle 48×48 SMDH icon & metadata preview with install status, multi-select batch install/install-and-delete queue, New 3DS Core 2 prefetch ring, and offline `seeddb.bin` + optional CDN Seed import. |
| **4** | **CIA Bridge Receiver** | FBI / CIA Bridge (`TCP :5000`, `UDP :5001`) | Compatible with PC push tools; supports optional HTTP `gzip`/`deflate` (`zlib`) streaming decompression with configurable compression level and buffer sizes. |

---

## Key Features

- **PICA200 GPU Bitmap Engine (`citro3d`)**: Renders Fusion Pixel 12px bitmaps at 60fps via a 64 KiB `512×256 GPU_A4` dynamic Morton glyph atlas (`GPU_NEAREST`), VRAM render targets (zero depth buffer), semi-transparent modals, ETA estimation, and zero-deswizzle `RGB565` SMDH icon upload—staying well within Old 3DS RAM budgets.
- **Safe & Fast Transfer Engine**: True HTTP/1.1 Keep-Alive, pre-transfer SD free-space checks, `.part` atomic file commits, configurable async slot queues (`0` direct or `2`–`32` slots) with contiguous batch writes (`512K`–`4M`), and human-readable 3DS `AM/FS` error diagnostics.
- **Smart Seed Import & Screen-Off Power Saving**: Searches `sdmc:/fbi/seed/<TitleID>.dat` → `sdmc:/gm9/support/seeddb.bin` / `sdmc:/3ds/seeddb.bin` → optional Nintendo CDN (`Online Seed` toggle). Press `L` during transfers or local installs to toggle dual-screen LCD backlight off (`gspLcd` + `aptHook` auto-wake protection).
- **In-App GitHub Releases Self-Updater**: Press `X` in **Settings** to check `releases/latest` and update in place (atomic `.3dsx` replacement or streaming `.cia` self-install).
- **Multilingual 3DS & Web UI (4 Built-in Locales)**:
  - Powered by [`ctr-i18n`](https://github.com/unfly93/ctr-i18n) with built-in **English**, **简体中文**, **繁體中文**, and **日本語**, auto-detecting the console language (`Auto`) with live preview in **Settings → Language**.
  - Drop community translation packs (`<lang>.json`, e.g., `fr.json`, `es.json`) into `sdmc:/3ds/3dsdrop/lang/` for hot-override discovery with runtime ARM32 `printf` format validation.
  - Web UI supports all 4 built-in languages with a toolbar switcher and automatic sync with the console's active language via `/api/info`.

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
| `X` | Open Custom Directory Manager *(LocalSend & CIA Bridge)* / Toggle QR Code & Activity Log *(Web)* |
| `Y` | Toggle `.cia` mode: `Auto-Install` / `Save Only` *(LocalSend & CIA Bridge)* |
| `L` | Toggle dual-screen LCD backlight off for power saving (any button wakes) |
| `SELECT` | Open Settings (when idle) |
| `B` | Cancel active transfer, or return to Home when idle |
| `START` | Return to Home |

### Local CIA Installer
| Input | Action |
| --- | --- |
| `Up` / `Down` | Move cursor (hold for repeat; hover 150ms for SMDH icon & metadata) |
| `Left` / `Right` | Toggle select-all `.cia` in folder / mark-unmark current `.cia` for batch queue |
| `L` / `R` | Page up / down (10 items); press `L` during install to toggle LCD backlight off |
| `A` | Open folder, install `.cia`, or start batch install when items are marked |
| `X` | Install and delete `.cia` (or batch install & delete when marked) |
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
| `X` | Check for updates via GitHub Releases (`.3dsx` / `.cia` self-update) |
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
| `sdmc:/gm9/support/seeddb.bin` | Optional offline GodMode9 Seed database (also checks `sdmc:/3ds/seeddb.bin`) |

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

# Validate locale JSON files & run host GPU Morton/A4 atlas tests
make check-i18n
make test-gpu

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
