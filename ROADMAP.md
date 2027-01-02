# 3DSDrop 2.0 路线图与架构计划书

**目标定位**：将 3DSDrop 从「轻量高速接收器（v1.x）」演进为 **「60fps GPU 点阵硬件渲染 · 全能 3DS 无线传输与资产管理工作站（v2.0）」**。

## 核心工程红线

1. **Old 3DS 友好**：GPU 与新增功能的主内存（Heap + Linear RAM）总增量严格控制在 **≤ 400 KiB**，绝不挤压 `soc:u` 与传输引擎环形槽位。
2. **吞吐零倒退**：LocalSend / Web / CIA Bridge / 本地安装的峰值与均速只升不降，保留 1s 刷新节流与「不刷新」极限档位。
3. **像素锐利与全字库**：保留 `romfs:/font12.bin`（Fusion Pixel 12px，36,180 字形），日/美/欧/港台/国行主机开箱即用，不依赖额外 `.bcfnt`。
4. **全链路多语言**：所有 3DS 端与 Web 端新增文案、诊断与提示 100% 纳入 `ctr-i18n` 与 Web I18N，并通过 `make check-i18n` 门禁。

---

## 分阶段里程碑（Milestones）

### M1：PICA200 GPU 点阵硬件渲染地基（`v2.0.0-alpha.1`）
- **GPU 动态字形图集引擎**（`source/font12.h`, `source/font12.c`, `source/ui_vshader.v.pica`）：
  - 引入 `citro3d` + `picasso` 自定义 2D 顶点着色器（单流支持矩形色块与文本图集混合批处理）。
  - 在 VRAM 创建上下屏 RenderTarget（关闭深度缓冲 `depthFmt = -1`，零主内存占用），命令队列收敛为 `64 KiB`。
  - 在 Linear RAM 分配 `512×256 GPU_A4`（64 KiB，512 个 `16×16` 槽位）动态字形图集，采样器设为 `GPU_NEAREST`（像素 100% 锐利），通过 TEV 将顶点色与贴图 Alpha 相乘，任意颜色复用同一字形槽。
  - 启动预热 ASCII `0x20–0x7E`，其余汉字按需从 `font12.bin` 解包为 8×8 Morton 瓦片写入并加当前帧代际保护（绝不驱逐本帧在用槽位），单帧统一 `GSPGPU_FlushDataCache()`。
  - 支持 RGBA 半透明填充（`RGBA8(r, g, b, a)`），用于模态确认框背景遮罩与视觉层次。
- **统一帧生命周期 & 清理旧同步补丁**：
  - 提供 `ui_frame_begin()` / `ui_frame_end()` 统一帧管理，彻底移除全项目用于 CPU 双缓冲同步的 `botSync = 2`、`topSync = 2`、`dirty = 2` 逻辑。
  - 保证 `swkbdInputText()` 等系统 Applet 始终在帧外安全调用。
- **体验即时提升**：
  - 所有网络传输页（`net_ui.c`）与本地安装页（`cia_browser.c`）补齐 **ETA 剩余时间预估**。
  - `cia_browser.c` 确认弹窗支持 GPU 半透明遮罩。
  - 编写主机端 Morton / `GPU_A4` 排布单元测试，纳入 `make test-gpu`。

### M2：底层性能修复与历史债务清理（`v2.0.0-alpha.2`）
- **修复 `web_srv.c` 假 Keep-Alive**：默认遵循 HTTP/1.1 长连接（仅在客户端 `Connection: close` 或错误时断开），`send_r()` 与 `send_romfs()` 正确透传长连接，消除翻目录反复握手与 50ms 关闭等待。
- **Web 下载提速**：`GET /api/file` 复用已打开的 `c->sdmcArch`，读块由 32 KiB 提升至 128–256 KiB。
- **解除 `cia_browser.c` 256 项目录硬上限**：改为按需动态扩容（上限 4096），彻底解决大目录截断。
- **传输前空间预检 + `.part` 原子落盘**：开始接收前通过 `FSUSER_GetArchiveResource()` 校验可用空间；普通文件写入 `.part` 临时文件，完整校验后再原子重命名。
- **人类可读错误码诊断**：新增 `ctr_err_desc(Result)`（接入 `ctr-i18n`），翻译高频 `AM/FS` 错误码。
- **历史债务清理**：移除 `web_srv.c` 失效路由（`/font.ttf`、`/lang/zh.json`），统一 `APP_VERSION` 宏，统一复用 `dir_picker_load_current()`。

### M3：3DS 实机效率飞跃与内置多语言扩充（`v2.0.0-beta.1`）
- **CIA 元数据与 SMDH 图标零转换直显**：
  - 光标停留 150ms 后按需读取 `.cia` TitleID + SMDH（16 槽 LRU 缓存），下屏展示真实游戏名、发行商、本体/补丁/DLC 标签及 `AM_GetTitleInfo()` 安装状态。
  - 48×48 SMDH 图标原生即为 6×6 个 8×8 Morton `RGB565` 瓦片，直接拷入 `64×64 GPU_RGB565` 纹理上屏（零 CPU 像素反交错）。
- **本地 CIA 批量勾选队列安装**：支持多选/一键全选当前目录 `.cia`，连续队列安装/装并删，失败记录日志并继续下一项。
- **离线 `seeddb.bin` 支持 + 在线拉 Seed 开关**：查找链升级为 `sdmc:/fbi/seed/<tid>.dat -> seeddb.bin (gm9/3ds) -> 可选 Nintendo CDN`。
- **挂机传输一键息屏省电（`gspLcd`）**：传输/安装期间按快捷键关双屏背光，按键/完成/报错/APT 挂起或退出时经 `aptHook` 强制亮屏。
- **Web 二维码直连**：集成轻量纯 C QR 码生成器，Web 模式屏幕直绘 `http://<IP>:8080/` 像素二维码。
- **内置多语言扩充（原 P2 提前并入）**：
  - 基于 `ctr-i18n` 补齐 `locales/zh-TW.json`（繁體中文）与 `locales/ja.json`（日本語），同步扩充 Web 端 `index.html` 的 `zh-TW` / `ja` 词条，直接覆盖三大东亚语区与英语。

### M4：Web 遥控台、LocalSend 文本/直链拉取与一键自更新（`v2.0.0`）
- **Web 端 2.0 遥控台**：
  - 顶栏实时 3DS 电量/充电/SD 容量状态胶囊。
  - 上传 CIA 达 100% 时明确提示「正在 3DS 上完成安装与 Seed 导入…」。
  - 支持从 Web 端远程触发安装 SD 卡上已有的 `.cia`（`POST /api/install`，带互斥会话锁防冲突）。
  - Web 远程设置与实时日志抽屉（`GET/POST /api/settings`、`GET /api/logs`）。
  - 快捷目录书签、`/DCIM` 图片缩略图预览、关键系统路径（`/boot.firm`、`/Nintendo 3DS`、`/luma`）防误删二次确认护栏。
- **LocalSend 文本消息 & 远程 URL 拉取安装（原 P2 并入）**：
  - 扩展 LocalSend v2 接收器支持 `text/plain` 消息接收与剪贴板/历史查看。
  - 当检测到文本为 `http(s)://...cia` 直链时，自动弹窗询问是否直接通过 `libcurl` 流式拉取安装到 3DS（复用异步传输引擎与进度界面）。
- **应用内一键自更新（原 P2 并入）**：
  - 复用已链接的 `libcurl` + `mbedtls` + `jansson`，在设置页新增「检查更新」项。
  - 请求 `https://api.github.com/repos/unfly93/3dsdrop/releases/latest` 比对版本号，自动识别当前运行形态：`.3dsx` 直接下载原子覆盖自身路径，`.cia` 通过 `AM` 流式自安装升级。

---

## 验收基准（Definition of Done）

- **帧率与耗时**：全界面在 Old 3DS / New 3DS 稳跑 60fps，单帧 GPU 提交 `drawTicks` < 1.5 ms。
- **内存红线**：相较 v1.1，空闲态 `settings_get_heap_mem()` 增量 ≤ 400 KiB，Old 3DS 默认档位无新增降级。
- **测试与构建**：`make test-gpu`、`make check-i18n` 与全量 `make`（`.3dsx` + `.cia`）零警告通过，GitHub Actions 全绿。
- **配置兼容**：老版本 `sdmc:/3ds/localsend3ds_cfg.txt` 与目录列表 100% 向后兼容。
