# 3DSDrop

[![Platform: Nintendo 3DS](https://img.shields.io/badge/Platform-Nintendo%203DS-red.svg)](#安装方式)
[![Build & Release](https://github.com/unfly93/3dsdrop/actions/workflows/release.yml/badge.svg)](https://github.com/unfly93/3dsdrop/actions/workflows/release.yml)
[![Latest Release](https://img.shields.io/github/v/release/unfly93/3dsdrop?include_prereleases&label=Release)](https://github.com/unfly93/3dsdrop/releases)
[![i18n: ctr-i18n](https://img.shields.io/badge/i18n-ctr--i18n-blue.svg)](https://github.com/unfly93/ctr-i18n)

**面向 Nintendo 3DS 的一站式无线传输与高速 CIA 安装工具（`.3dsx` / `.cia`）。**

[English](README.md) | [简体中文](README_zh.md)

---

## 项目简介

**3DSDrop** 将 3DS 常用的 4 种无线传包与本地安装场景整合进一个轻量自制软件中，内置共享异步环形缓冲传输引擎、Fusion Pixel 12px 点阵中英文字库以及基于 [`ctr-i18n`](https://github.com/unfly93/ctr-i18n) 的多语言框架。

### 四大核心模式

| 序号 | 模式 | 协议 / 端口 | 核心能力 |
| --- | --- | --- | --- |
| **1** | **LocalSend 接收器** | LocalSend v2（`TCP/UDP :53317`） | 局域网组播/广播自动发现；支持直传文件到自定义 SD 目录，或流式直装 `.cia`（不占双倍 SD 卡空间）。 |
| **2** | **Web 文件服务器** | HTTP（`TCP :8080`） | 浏览器访问 `http://<3DS-IP>:8080/` 管理 SD 卡：支持拖拽上传文件/文件夹、列表/网格视图、排序搜索、剪切粘贴重命名删除、右键菜单（含刷新），上传 `.cia` 自动弹窗选择「直接安装」或「放到当前目录」。 |
| **3** | **本地 CIA 安装器** | 本地 SDMC（`FSUSER` / `AM`） | 浏览 SD 卡目录、安装或「安装并删除」`.cia`、递归删除文件/文件夹、New 3DS 核 2 后台预读环形缓冲、自动导入 Seed。 |
| **4** | **CIA Bridge 接收器** | FBI / CIA Bridge（`TCP :5000`，`UDP :5001`） | 兼容电脑端 CIA Bridge 推送；支持可选 HTTP `gzip`/`deflate`（`zlib`）流式解压与压缩等级配置。 |

---

## 核心特性

- **异步环形缓冲传输引擎**：网络收包与 SD/AM 写入解耦，支持 `0` 槽直通或 `2`–`32` 槽异步队列、连续合批写盘（`512K`–`4M`），内存吃紧时无阻塞逐级降级并在日志输出浓缩降级报告。
- **深度可调的本地安装加速**：支持 `128K`–`2M` 单块缓冲、双缓冲、New 3DS 核 2 后台预读（`1`–`2` 槽）、FS 共享优先级调节、安装界面刷新节流（`1s` / `不刷新`）、安装期间自动禁止休眠，并内置 ARM11 滴答打点调试（`滴答打点(调试)`）。
- **离线优先的 Seed 自动导入**：安装完成后优先读取本地 `sdmc:/fbi/seed/<TitleID>.dat` 零等待导入；未命中且已连 Wi-Fi 时，对标准游戏本体（`00040000`）自动从 Nintendo CDN 拉取导入。
- **共享自定义目录列表**：在 LocalSend 与 CIA Bridge 模式下按 `X` 可管理最多 16 个常用保存目录，支持软键盘新增、`L`/`R` 调序与一键删除。
- **3DS 端 + Web 端全量多语言**：
  - 3DS 端接入 [`ctr-i18n`](https://github.com/unfly93/ctr-i18n)，内置 **简体中文** 与 **English**，默认 `自动` 跟随系统语言，在 **设置 → 界面语言** 支持实时预览切换。
  - 支持 SD 卡社区语言包热覆盖：将 `<语言码>.json`（如 `ja.json`、`zh-TW.json`、`fr.json`）放到 `sdmc:/3ds/3dsdrop/lang/` 即可被设置页自动扫描发现，并具备运行时 ARM32 `printf` 占位符防崩溃校验。
  - Web 端内置中英文界面与工具栏语言切换器，默认 `自动` 模式下会通过 `/api/info` 与 3DS 当前生效语言自动同步。

---

## 安装方式

前往 [GitHub Releases](https://github.com/unfly93/3dsdrop/releases) 下载最新正式版或预发布版：

- **`.cia`（推荐）**：使用 FBI 等工具安装 `3dsdrop.cia`，直接从桌面图标启动。
- **`.3dsx`**：将 `3dsdrop.3dsx` 放入 `sdmc:/3ds/3dsdrop/3dsdrop.3dsx`，通过 Homebrew Launcher 启动。

---

## 按键说明

### 主界面
| 按键 | 功能 |
| --- | --- |
| `上` / `下` 或触屏 | 选择功能模式（LocalSend / Web / 本地 CIA / CIA Bridge） |
| `A` 或点击卡片 | 进入对应模式 |
| `SELECT` | 打开 **性能与调优设置** |
| `START` | 退出程序 |

### 网络传输模式（LocalSend / Web / CIA Bridge）
| 按键 | 功能 |
| --- | --- |
| `X` | 打开自定义保存目录列表 *(LocalSend / CIA Bridge)* |
| `Y` | 切换 CIA 处理模式：`自动安装` / `仅保存` *(LocalSend / CIA Bridge)* |
| `SELECT` | 空闲时打开设置菜单 |
| `B` | 传输中取消当前任务；空闲时返回主界面 |
| `START` | 返回主界面 |

### 本地 CIA 安装器
| 按键 | 功能 |
| --- | --- |
| `上` / `下` | 移动光标（支持长按连发） |
| `L` / `R` | 上下翻页（每次 10 项） |
| `A` | 进入文件夹或安装选中的 `.cia` |
| `X` | 安装并删除选中的 `.cia` |
| `Y` | 删除选中的文件或文件夹（递归） |
| `SELECT` | 打开设置菜单 |
| `B` | 返回上一级目录 / 退出到主界面（安装中长按 `B` 可取消） |
| `START` | 返回主界面 |

### 性能与调优设置（`SELECT`）
| 按键 | 功能 |
| --- | --- |
| `L` / `R` | 切换分页（`常规与本地` / `网络传输`） |
| `上` / `下` | 选择设置项 |
| `左` / `右` | 调整档位（切换语言时即时预览） |
| `Y` | 重置为当前机型推荐默认值（区分 New 3DS / Old 3DS） |
| `A` | 保存并生效（不退出设置页） |
| `B` / `SELECT` | 返回上一界面（未按 `A` 保存的修改会自动回滚） |

---

## SD 卡配置文件与路径

| 路径 | 用途 |
| --- | --- |
| `sdmc:/LocalSend` | 默认文件保存目录 |
| `sdmc:/3ds/localsend3ds_cfg.txt` | 持久化设置（界面语言、缓冲大小、槽位数、zlib、调试打点等） |
| `sdmc:/3ds/localsend3ds_dir.txt` | 当前选中的默认保存目录 |
| `sdmc:/3ds/localsend3ds_dirs.txt` | 自定义保存目录预设列表 |
| `sdmc:/3ds/3dsdrop/lang/*.json` | 可选 `ctr-i18n` 社区语言包与热覆盖目录 |
| `sdmc:/fbi/seed/<TitleID>.dat` | 可选离线 16 字节 CIA Seed 文件 |

---

## 贡献翻译

1. 复制 [`locales/en.json`](locales/en.json) 并命名为 `<BCP-47语言码>.json`（例如 `ja.json`、`zh-TW.json`、`fr.json`）。
2. 将 `"LANG_NATIVE_NAME"` 改为该语言的原生名称（例如 `"日本語"`、`"繁體中文"`、`"Français"`）。
3. 保持每条词条中的 `printf` 占位符类型与数量一致（`%s`、`%d`、`%.2f`、`%08lX` 等），`ctr-i18n` 会在构建期和运行时双重校验 ARM32 格式安全。
4. 无需重新编译即可直接把文件放进 `sdmc:/3ds/3dsdrop/lang/<语言码>.json` 在 3DS 实机测试；提交 PR 前可本地运行校验：

```bash
make check-i18n
```

---

## 从源码编译

### 环境依赖

- [devkitPro / devkitARM](https://devkitpro.org/) 与 `libctru`
- 3DS portlibs：`3ds-zlib`、`3ds-curl`、`3ds-mbedtls`、`3ds-jansson`
- `python3`（用于 `ctr-i18n` 代码生成与词条校验）
- 可选（打包 `.cia` 所需）：`PATH` 中的 `makerom` 与 `bannertool`

### 编译命令

```bash
git clone --recursive https://github.com/unfly93/3dsdrop.git
cd 3dsdrop

# 校验多语言 JSON 与 printf 占位符
make check-i18n

# 编译生成 output/3dsdrop.3dsx 与 output/3dsdrop.cia
make
```

如果此前克隆时未带 `--recursive`，请先初始化 `ctr-i18n` 子模块：

```bash
git submodule update --init --recursive
```

---

## 致谢

- [Steveice10/FBI](https://github.com/Steveice10/FBI) — CIA 安装与 Seed 导入参考（MIT License）
- [tinaut1986/NSA](https://github.com/tinaut1986/NSA) — Web 文件管理界面灵感与图标集基础（MIT License）
- [TakWolf/fusion-pixel-font](https://github.com/TakWolf/fusion-pixel-font) — Fusion Pixel 12px 点阵字体（SIL OFL 1.1）
- [unfly93/ctr-i18n](https://github.com/unfly93/ctr-i18n) — 轻量级 Nintendo 3DS C11 多语言库（MIT License）
