# S31 图形化文件管理器 / 音乐 / 视频播放器 — 项目交接文档

> **文档版本**：1.0  
> **整理时间**：2026-12-16 21:03（Asia/Shanghai）  
> **工程目录**：`E:/esp_src/s31_filemgr_gsp`  
> **当前工作目录 / 测试与日志目录**：`E:/项目`  
> **目标硬件**：ESP32-S31 + 460×460 AMOLED + CST820 触摸 + TF 卡 + 16MB PSRAM + 16MB Flash  
> **最后一次固件验证**：2026-12-16 18:51（COM3 烧录完成并抓取启动日志）  
> **最后一次编辑器验证**：2026-12-16 18:52（无头 Edge，277/277 断言通过）  
> **本文档生成时状态**：COM3 仍在；18:51 之后未再次烧录；板上运行的应是 18:45 构建的最终固件（详见“当前交付状态”）。

---

## 0. 一页速览（给赶时间的人）

### 0.1 当前是什么状态

- 这是一个 **LVGL 8.4** 的完整嵌入式 UI 工程，已经实现：
  - 文件管理器（浏览、重命名/移动、删除、新建文件夹、文本/图片预览）
  - 横向滑动桌面（`pages.home`，默认 2 页 × 4 磁贴，最多 6 页/32 磁贴）
  - 音乐播放器（MP3/WAV/FLAC、蓝牙 A2DP、封面、歌词自动换行/同步、二次元风格界面）
  - 视频播放器（MJPEG AVI 硬件解码 / H.264 Baseline MP4 软解、AAC/PCM/MP3 音频、A2DP 输出）
  - 全局下拉快捷设置、Wi‑Fi STA、经典蓝牙 SPP/BT 扫描、自动连接
  - 独立浏览器布局编辑器 `tools/layout_editor.html`（首页 / 音乐页 / 视频页，主题 JSON v5）
  - **视频页 v5 完整主题化 + “极致版”自由编辑**：13 个固定视频图层全部可编辑，视频页支持最多 16 个自定义形状图层与视频动作
- 当前固件：`build/esp32s3-idf5_co5300-qspi_lvgl8.bin`，**4,995,648 字节**，SHA-256 `89CD3A0898A74050235490DA248FA25AE08EDB15074EF7E151C659DEC83A4E92`；ELF SHA-256 `23EC5B60EE87FB3ACD1DC9B73DE632A18D8CB1EB1FEA9207DE967527465EC49C`。
- 当前内嵌主题：`main/theme.json`，**v5**，120,692 字节，SHA-256 `6F04E5AA531891583F62130C7F5296BDE82190B153768A4A0C794BDE1E2D0DD4`。与编辑器默认导出 `E:/项目/.tmp_video_default_theme.json`、`E:/项目/video_theme_v5_default.json` 完全一致。
- **TF 卡 `/sdcard/theme.json` 最后一次验证时仍是旧 v3，并且含旧版 `pages.video`**。最终固件会忽略旧视频节，视频页使用新默认布局 + 音乐背景回退；要使用编辑器里的视频页自定义，必须导出 v5 主题并覆盖 `/sdcard/theme.json` 后重启。
- 编辑器回归测试：**277 项通过 / 0 失败**，无未捕获 JS 异常，无 console warning/error。
- 固件编译：最终构建无 warning / error；`t_other` 未使用变量已清理。
- **没有 Git 版本库**（`.git` 不存在）。改动主要靠磁盘文件、备份 JSON 和历史日志追踪；接手后建议先初始化 Git。

### 0.2 接手人先做这五件事

1. **不要引入 GSP / ESP-GSP Studio 迁移**：项目曾尝试迁移，后被否决并恢复为 LVGL 8 工程；`E:/esp_src/s31_filemgr_gsp_archive_20261216_1026` 是当时的归档。当前所有功能都基于 LVGL 8.4 + 主题编辑器。
2. **先读** `README.md`（完整开发手册，619 行）和本文件；尤其注意“内存与任务”一节——**任何可能执行 flash/NVS 操作的任务，其栈必须留在内部 RAM**。
3. **确认板子、串口、TF 卡**：串口当前为 `COM3`；TF 卡内容最后观察到 66 首歌、10 个视频。TF 卡主题文件目前是旧 v3；需要替换为新 v5 主题才能测试编辑器里的视频布局。
4. **不要照抄 README 的“烧录”章节**：那是旧工程路径/旧烧录速度说明（旧工程为 `E:/esp_src/s31_filemgr`，构建目录 `E:/esp_build/filemgr`，esptool 921600）。当前正确构建/烧录方式见本文件第 2 节：工程 `E:/esp_src/s31_filemgr_gsp`，构建目录 `build`，`idf.py -B build -p COM3 flash`，实测约 5 分钟。
5. 先跑一次 `node E:/项目/.tmp_video_editor_test.mjs` 验证编辑器与默认主题；不要在生产固件上随意改动内部 RAM 配置。

### 0.3 当前最重要的未闭环事项

- [ ] **人工实机验证**视频页 v5：顶栏图标/标题位置、视频区圆角、进度条/时间/上拉条、列表/设置背景、中央三键、自定义图层动作的实际点击。
- [ ] **把 v5 主题放到 `/sdcard/theme.json`** 后验证 `pages.video` 真正生效（当前 SD 主题是 old v3，固件走的是“忽略旧视频节 + 新默认布局 + 音乐背景回退”路径）。
- [ ] 验证视频区尺寸改变后的**真实播放**（动态帧缓冲、等比/铺满、seek、MP4/AVI）。
- [ ] Buffer 扩容实验（1/5 屏 LVGL 双缓冲、256KB 音频环、64KB 音乐读取块、128KB 视频预读）的**主观流畅度/延迟收益**尚未由用户实机对比。
- [ ] 视频列表/设置/菜单/错误弹窗仍为固定样式；视频中央三键的 `buttonIcons`/`buttonActions` 字段仍不生效（有意保留，见限制）。
- [ ] README 的旧烧录章节/旧工程路径需要后续维护；目前在交接文档中纠正。
- [ ] 测试脚本目前都在 `E:/项目/.tmp_*`，未纳入工程版本管理；建议移入 `tools/tests/` 并补 README 指引。

---

## 1. 硬件、软件环境与目录

### 1.1 硬件与引脚

| 项目 | 参数 | 备注 |
|---|---|---|
| 主控 | ESP32-S31 | 320 MHz；项目名仍叫 `esp32s3-idf5_co5300-qspi_lvgl8`，是历史命名，**不要改 target** |
| 内置/外部 RAM | 16MB octal PSRAM，200 MHz | 当前实际识别 `Found 16MB PSRAM`；驱动支持 64MB 枚举但未验证换芯片 |
| Flash | 16MB | 实际构建 flash mode `dio`、80MHz；分区表见下 |
| 屏幕 | CO5300 460×460 AMOLED，QSPI，40 MHz | `EXAMPLE_LCD_X_GAP=10`，`Y_GAP=0`，16bpp；`psram_dma_direct=true` |
| 触摸 | CST820，I2C0 400 kHz，地址 0x15 | 失败时允许无触摸继续运行（日志 warning） |
| TF 卡 | SDMMC 4-bit，默认 20 MHz，失败降级 400 kHz | 挂载点 `/sdcard`；FATFS |
| 音频 | 经典蓝牙 A2DP（SBC 44.1kHz 立体声） | 板子无扬声器/功放，音乐与视频声音都走 A2DP |
| 串口 | COM3，115200 日志 | USB 串口；没有暴露给 PC 的 TF 读卡器盘符 |
| 屏幕亮度 | 默认 80%，运行时可调 | `app_set_brightness()` / 下拉设置滑块 |

**显示屏 QSPI 引脚（`main/main.c`）**

| 信号 | GPIO |
|---|---|
| CS | 4 |
| PCLK | 5 |
| DATA0..DATA3 | 6 / 7 / 8 / 9 |
| RST | 3 |
| TE | 2（未使用） |
| EN / VCI_EN | 10（S31 专有，高有效） |

- Host：`SPI2_HOST`；LCD 像素时钟 40 MHz；`LCD_BIT_PER_PIXEL` 16；初始命令在 `lcd_init_cmds[]`。
- LVGL：tick 2 ms，任务栈 10 KB（**内部 RAM**），优先级 2；`lvgl_mux` 保护所有 UI 调用。
- 显示缓冲：1/5 屏高度，双缓冲，每块 84,672 字节（92 行），见“内存”。

**触摸 I2C 引脚**

| 信号 | GPIO |
|---|---|
| SCL | 11 |
| SDA | 12 |
| RST | 13 |
| INT | 14 |

**TF 卡引脚（`main/filemgr.c`）**

| 信号 | GPIO |
|---|---|
| CLK | 24 |
| CMD | 25 |
| D0 / D1 / D2 / D3 | 20 / 21 / 22 / 23 |

### 1.2 软件依赖

- **ESP-IDF v6.1.1**，目标 `esp32s31`；环境加载脚本：`C:/Espressif/idf61_env.ps1`。
- Python 环境：`C:/Espressif/tools/python/v6.1.1/venv`。
- 组件声明见 `main/idf_component.yml`：
  - `lvgl/lvgl` 8.4.*（当前 8.4.0）
  - `espressif/esp_lcd_co5300` 2.0.*
  - `espressif/esp_audio_codec` >=2.7.0
  - `espressif/esp_h264` ~1.3.8
  - `espressif/esp_extractor` ~1.0.5
- `dependencies.lock` 固定当前解析版本；不要随意升级 LVGL 或改动 H.264/extractor 主版本。
- 编辑器测试环境（仅 PC 侧，不需要板子）：
  - Node.js v26.13.1
  - Microsoft Edge：`C:/Program Files (x86)/Microsoft/Edge/Application/msedge.exe`
  - CDP 端口 9333；无 Playwright/Selenium，测试脚本直接用原生 WebSocket + CDP。
- 视频转换：`tools/convert_video.cmd` / `tools/convert_video.ps1`，依赖 ffmpeg（脚本会找 `tools/ffmpeg.exe`、`E:/tools/ffmpeg/ffmpeg.exe` 或 PATH）。
- 字体生成：`tools/gen_music_icons.py`（Python + Pillow，图标源图在 `tools/music_icons_src/`）；中文字库用 `lv_font_conv` 生成，方法见 README。

### 1.3 分区表与 Flash 布局

`partitions.csv`：

| 分区 | 类型 | 偏移 | 大小 | 备注 |
|---|---|---:|---:|---|
| nvs | data/nvs | 0x9000 | 0x6000 | Wi‑Fi/BT 密钥等 |
| phy_init | data/phy | 0xF000 | 0x1000 | PHY 校准 |
| factory | app/factory | 0x10000 | 8 MB | 固件；当前镜像 4,995,648 B，约 40.5% 空闲 |

- 16MB Flash；分区后约 7.94MB 未分配（0x810000 之后），当前未使用。
- App 镜像 4.99MB 中包含约 1.6MB 的 24px 中文字库（21,344 字形，1bpp）；32px 字库已生成但当前未被引用，链接时会被裁掉。
- 最终镜像、ELF 哈希见第 3 节。

### 1.4 关键目录与文件

| 路径 | 作用 | 注意 |
|---|---|---|
| `E:/esp_src/s31_filemgr_gsp` | **当前工程根目录** | 所有新工作都在这里 |
| `E:/esp_src/s31_filemgr` | 稳定参考工程/旧版 | 未改动；不要误认为当前工程 |
| `E:/esp_src/s31_filemgr_gsp_archive_20261216_1026` | GSP 迁移尝试的归档 | 已被否决，只作历史存档；不要恢复成当前工程 |
| `E:/项目` | 测试脚本、截图、构建/烧录/启动日志、临时主题 | 这些不在工程目录内，注意保留 |
| `main/` | 固件源码 | 见 1.5 |
| `tools/layout_editor.html` | 独立主题/布局编辑器 | 单文件 HTML，不联网 |
| `tools/music_icons_src/`、`tools/gen_music_icons.py` | 图标源与生成脚本 | 图标是白色 line icons |
| `theme/background.jpg`、`theme/theme.json` | 旧版主题/背景素材 | **当前运行不直接读取**；当前默认主题是 `main/theme.json` |
| `build/` | 当前构建产物 | `esp32s3-idf5_co5300-qspi_lvgl8.bin/.elf` |
| `README.md` | 开发手册与踩坑记录 | 619 行；部分烧录/路径信息已过期 |
| `HANDOVER.md` | 本交接文档 | 最近状态与操作以此为准 |

### 1.5 主要源文件职责

| 文件 | 职责 |
|---|---|
| `main/main.c` | 屏幕/触摸/LVGL/QSPI/PSRAM 初始化；各应用初始化；1/5 屏绘制缓冲；LVGL 任务 |
| `main/theme.h/.c` | 主题 v5 结构、JSON 解析、背景 JPEG 解码、v3/v4 兼容、默认布局、`theme_*_get()` |
| `main/home.c/.h` | 桌面：Tileview 横向页面、磁贴、页指示点、状态栏、Tile 动作 |
| `main/filemgr.c/.h` | 文件管理器、TF 挂载、文件列表、操作菜单、文本/图片预览 |
| `main/settings.c/.h` | 顶部下拉快捷设置、Wi‑Fi 页、蓝牙页、自动连接、亮度/音量入口 |
| `main/appcfg.c/.h` | `/sdcard/config/settings.txt` 读写与默认值 |
| `main/music_player.c/.h` | MP3/WAV/FLAC 扫描、解码、PCM 环形缓冲、播放/seek/音量、A2DP 消费 |
| `main/music_meta.c/.h` | ID3v2、封面定位、LRC 解析、时长/图元信息 |
| `main/music_cover.c/.h` | 硬件 JPEG 解码、最近邻/双线性缩放、cover 裁切、box blur |
| `main/music_bt.c/.h` | A2DP source 状态机、AVRCP、SPP/蓝牙设备交互、重连 |
| `main/music_ui.c/.h` | 音乐页 UI、主题应用、歌词动态排版、自定义图层、列表/设置/菜单 |
| `main/music_icons.c/.h` | 编译进固件的白色线框图标（back/doc/note/grid/loop/prev/play/pause/next/volume/output） |
| `main/video_player.c/.h` | AVI/MP4 解封装、MJPEG/H.264/AAC/PCM/MP3、帧缓冲、动态显示区尺寸、音画同步、seek |
| `main/video_ui.c/.h` | 视频页 v5 主题布局、Z 排序、背景、自定义图层/动作、列表/设置/菜单/错误弹窗 |
| `main/cjk_font_24.c` | 实际使用的中文字库（21,344 字形，1bpp，约 10MB 源码 / 链接约 1.6MB） |
| `main/cjk_font_32.c` | 生成的 32px 字库，当前未引用、会被裁剪 |
| `main/cjk_font_18.c`、`cjk_font_20.c` | 历史遗留文件，**不在 `main/CMakeLists.txt` 的 SRCS 中**，不参与构建 |
| `tools/layout_editor.html` | 首页/音乐页/视频页主题编辑、导入导出、图片压缩、冲突检查 |
| `tools/convert_video.*` | PC 端转码为 MJPEG AVI 或 H.264 Baseline MP4 |

### 1.6 版本控制、备份与命名历史

- **工程不是 Git 仓库**（`.git` 不存在）；所有改动只在磁盘上。建议接手后立刻 `git init` 并提交一份当前基线，再继续修改。
- 项目目录名带 `gsp` 是历史原因（曾尝试 ESP-GSP Studio 迁移）；**当前代码是 LVGL 8 工程**。不要因为名称而使用 GSP 的构建/场景系统。
- 历史备份/归档：
  - `E:/esp_src/s31_filemgr_gsp_archive_20261216_1026`：GSP 迁移尝试归档。
  - `E:/esp_src/s31_filemgr`：更早的稳定参考。
  - `E:/项目/.tmp_main_theme_v4_backup.json`：v4 主题备份（旧视频节、无 v5 内容）。
  - `E:/项目/.tmp_video_test_theme.json`：v5 测试主题（含 2 个视频自定义图层、440×330 视频区；仅用于验证）。
- `E:/项目` 下大量 `.tmp_*` 日志/脚本跨越多轮工作，甚至包含 GSP 时代文件；以本文“当前交付”和“验证记录”列出的为准，不要把旧日志当成当前状态。

---

## 2. 快速开始（构建、烧录、主题、测试）

### 2.1 构建

```powershell
. "C:/Espressif/idf61_env.ps1"
Set-Location "E:/esp_src/s31_filemgr_gsp"
idf.py -B build -DIDF_TARGET=esp32s31 build
```

- **必须**带 `-DIDF_TARGET=esp32s31`；当前 `sdkconfig` 的 target 已是 `esp32s31`，但 `sdkconfig.defaults` 顶部还残留 `esp32s3` 历史配置，重新从 defaults 生成配置时尤其注意。
- 构建产物：
  - `build/esp32s3-idf5_co5300-qspi_lvgl8.bin`
  - `build/esp32s3-idf5_co5300-qspi_lvgl8.elf`
- 固件内嵌 `main/theme.json`（`EMBED_TXTFILES`）；**改内嵌主题后必须重新 build + flash**。只改 SD 主题则不需要重编译。

### 2.2 烧录

```powershell
. "C:/Espressif/idf61_env.ps1"
Set-Location "E:/esp_src/s31_filemgr_gsp"
idf.py -B build -p COM3 flash
```

- 当前实测：写入约 4.75MB，耗时约 5 分钟（日志显示 134.1 kbit/s），"Hash of data verified" 后 "Hard resetting via RTS pin..."，`Done`。
- 烧录前确认 `COM3` 存在，且没有 `idf.py monitor` 占用端口。关闭监视器用 `taskkill /PID <pid> /T /F`。
- 旧的 README “烧录”节建议 921600 + esptool，是旧工程/旧镜像时代的做法；当前 `idf.py flash` 流程以本节为准。
- 烧录后可在启动日志中核对 `ELF file SHA256` 前缀与 `Get-FileHash build/...elf` 是否一致（这是判断“新固件是否真的跑起来”的最可靠办法）。

### 2.3 启动日志抓取（非交互）

串口日志抓取不能用交互式 monitor 直接阻塞；本项目历史使用以下方式：

```powershell
. "C:/Espressif/idf61_env.ps1"
Set-Location "E:/esp_src/s31_filemgr_gsp"
$p = Start-Process cmd.exe -ArgumentList '/c', 'idf.py -B build -p COM3 monitor --timestamps < NUL > "E:/项目/.tmp_boot.log" 2> "E:/项目/.tmp_boot.err"' -PassThru
Start-Sleep -Seconds 18
& taskkill /PID $p.Id /T /F | Out-Null
```

- 启动约 4~5 秒完成 UI 初始化；18 秒足以看到桌面、音乐/视频界面创建和蓝牙初始化。
- 常用日志关键字：
  - `ELF file SHA256` — 核对当前运行固件
  - `LVGL 绘制缓冲`
  - `Theme loaded from` / `Parsing theme JSON` / `Video layout` / `Legacy pages.video`
  - `home: 桌面已创建` / `music_ui: 音乐界面已创建` / `video_ui: 视频界面已创建`
  - `settings_init` / `蓝牙初始化后`
  - `Guru Meditation` / `assert failed` / `Backtrace:` — 崩溃排查
- 蓝牙 A2DP 在目标耳机/音箱不在附近时会反复出现 `A2DP 已断开` / `A2DP 断开后重连` / `BTA_AV_OPEN_EVT::FAILED`；这是正常环境现象，不是固件回归。

### 2.4 如何更新 / 测试主题（最常做的事）

1. 打开 `tools/layout_editor.html`（本地文件直接打开）。
2. 选择页签（首页 / 音乐页 / 视频页）并编辑，点「下载 theme.json」。
3. 将文件复制到 TF 卡根目录：`/sdcard/theme.json`（需要读卡器；PC 上没有该卡盘符）。
4. 重启设备（或复位）。
5. 看日志：
   - `Theme loaded from /sdcard/theme.json ...`
   - v5 视频页会打印 `Video layout loaded: 13 elements, N custom layers`，随后 `Video layout: theme, bg=...`
   - 如果旧主题：`Ignoring legacy pages.video (theme vN); using default video layout`，使用默认新视频布局 + 音乐背景图回退。
6. 若主题 JSON 无效：固件会依次尝试 `/sdcard/theme.json` → `/sdcard/theme/theme.json` → 内嵌 `main/theme.json`。日志能看到尝试路径。

**当前 TF 卡主题状态（最后一次验证）**：`/sdcard/theme.json` 是旧 v3，且包含旧版 `pages.video`（旧 7 元素、84/22 按钮布局）。最终固件已忽略旧视频节，视频页使用新默认布局，并用音乐主题背景图兜底；但这意味着**当前设备上视频页并未使用编辑器 v5 数据**。想测试自由编辑，必须把导出/提供的 v5 文件拷到 `/sdcard/theme.json` 并重启。

- 可直接测试的默认 v5 文件：`E:/项目/video_theme_v5_default.json`（与 `main/theme.json` 哈希一致）。
  - 注意：它是**默认主题**，包含默认首页/音乐页/视频页；覆盖 SD 卡会替换你现有的自定义音乐/首页布局。
  - 想保留已有 SD 主题的音乐/首页：在编辑器「导入 JSON」导入当前 `/sdcard/theme.json`，编辑器会保留音乐/首页、忽略旧视频节、补上新默认视频布局；再导出 v5。

### 2.5 编辑器测试

```powershell
Set-Location "E:/项目"
node .tmp_video_editor_test.mjs
```

- 脚本会自启无头 Edge（CDP 9333，临时 profile）并在结束时 `Browser.close` + `taskkill` + 删除临时目录；若 9333 已有 CDP 端点则复用（不会关闭别人的浏览器）。
- 结果：**277 passed / 0 failed / 277 total**（2026-12-16 18:52 运行）。
- 产物会被重写：
  - `E:/项目/.tmp_video_default_theme.json`
  - `E:/项目/video_page_editor_full.png`
  - `E:/项目/.tmp_video_editor_custom_action.png`
- 日志：`E:/项目/.tmp_video_editor_test_run.log`。
- 该测试覆盖：默认导出、逐元素属性/填充/圆角/文字色/图标色、真实 CDP 鼠标拖动缩放、自定义图层与动作、16 上限、冲突提示、编辑后导出、导出→导入→再导出一致性、异常/旧主题归一化、旧 v4 视频节忽略、音乐/首页冒烟、截图、JS 异常检查。
- 更早的编辑器专项测试（可选）：
  - `E:/项目/.tmp_custom_editor_test.mjs`（音乐页自定义图层）
  - `E:/项目/.tmp_home_editor_test.mjs`、`.tmp_home_limits_test.mjs`、`.tmp_home_final_smoke.mjs`（首页）
  - 上述旧测试不一定随 v5 更新；当前 v5 测试已包含音乐/首页冒烟。

### 2.6 已验证 / 未验证的固件主题测试方式

- 为验证 `pages.video` 解析/渲染路径，曾**临时**把 `theme.c` 的 SD 路径改成不存在路径，强制加载内嵌 v5 测试主题；启动验证后已恢复 SD 路径。**当前代码没有保留强制内嵌开关**。
- 可复现的临时方式（仅测试，完成后务必恢复）：
  1. 将测试 v5 主题拷到 `main/theme.json`（先备份当前文件）。
  2. 临时把 `theme.c` 中 `paths[]` 改为不存在的路径（如 `/nonexistent/theme.json`）。
  3. 构建、烧录、抓启动日志；验证完恢复 `paths[]` 与原 `main/theme.json`，重新构建/烧录正式固件。
- 不要长期保留这种测试改动；正常固件必须优先读取 SD 主题。
- 当前正式固件最后一次启动走的是 SD v3 旧主题回退，不是内嵌 v5 主题；内嵌 v5 的解析路径由测试主题验证（同 schema），最终内嵌默认主题的 JSON 结构与编辑器默认导出一致（哈希相同）。

### 2.7 视频转换

```powershell
# 拖拽文件到 tools/convert_video.cmd，或：
tools/convert_video.ps1 输入.mp4 -Mode avi|mp4|both [-AvHeight 340 -AvFps 20 -Mp4Height 340 -Mp4Fps 12] [-NoOpen]
```

- 推荐 **MJPEG AVI**（硬件解码，20fps 稳妥）。
- MP4 为软件 H.264，默认 460 宽 + 12fps；仅支持 Constrained Baseline；复杂场景/20fps 会卡顿甚至此前观察到重启/黑屏，必须谨慎。
- 生成的视频拷到 TF 卡根目录/子目录，进入「视频」即可播放。

---

## 3. 当前交付状态与最后验证

### 3.1 交付物哈希与版本

| 项目 | 值 |
|---|---|
| 最终固件 `build/esp32s3-idf5_co5300-qspi_lvgl8.bin` | 4,995,648 B；SHA-256 `89CD3A0898A74050235490DA248FA25AE08EDB15074EF7E151C659DEC83A4E92` |
| 最终 ELF `build/esp32s3-idf5_co5300-qspi_lvgl8.elf` | 29,716,768 B；SHA-256 `23EC5B60EE87FB3ACD1DC9B73DE632A18D8CB1EB1FEA9207DE967527465EC49C` |
| 内嵌主题 `main/theme.json` | v5；120,692 B；SHA-256 `6F04E5AA531891583F62130C7F5296BDE82190B153768A4A0C794BDE1E2D0DD4` |
| 编辑器 `tools/layout_editor.html` | 202,673 B；最后修改 2026-12-16 18:46:22 |
| 默认 v5 主题副本 `E:/项目/video_theme_v5_default.json` | 与 `main/theme.json`、`.tmp_video_default_theme.json` 同哈希 |
| 编辑器回归测试 | 277 passed / 0 failed |
| 视频页 v5 内嵌测试主题 | `.tmp_video_test_theme.json`（122,127 B，含 2 个视频自定义图层、视频区 440×330） |
| 旧 v4 主题备份 | `.tmp_main_theme_v4_backup.json`（66,458 B） |

- 构建时间：2026-12-16 18:45:47；烧录时间：18:51:23 左右完成；最终启动日志 18:51:44。
- 最终镜像比上一版（4,934,192 B，视频风格化那一版）大 61,456 B，增加了 v5 视频主题解析、自定义图层、动态视频区等代码和主题数据；**构建日志无 warning/error**。

### 3.2 最终固件启动验证（COM3，2026-12-16 18:51）

日志：`E:/项目/.tmp_video_theme_final_boot.log`

关键行：

```text
app_init: ELF file SHA256: 23ec5b60e...
theme: Parsing theme JSON v3
theme: Ignoring legacy pages.video (theme v3); using default video layout
theme: Theme loaded from /sdcard/theme.json, btn=56x8, bg=39477 bytes, home=2x8
theme: Video layout: default, bg=0 bytes, custom=0
settings: settings_init: internal=237KB largest=160KB psram=15.3MB
video_ui: 视频主题已应用: default, 自定义图层 0, 按钮 64x12
video_ui: 视频背景图已加载: 460x460 (music fallback)
video_ui: 视频界面已创建，共 10 个视频（上限 480P，画面=适应，循环=开）
settings: 蓝牙初始化后: internal=188KB largest=124KB psram=14.5MB
```

- 启动 ELF SHA 前缀 `23ec5b60e` 与最终 ELF 哈希一致。
- 未出现 panic/assert/backtrace；A2DP 因目标设备未连接产生的重连信息不属于回归。
- 当前视频页使用**默认 v5 布局 + 音乐主题背景回退**；旧 v3 主题中的旧视频节被忽略（这是有意修复的兼容行为）。
- 最后观察到 66 首歌曲、10 个视频；这是 TF 卡当前内容，不是固定常量。

### 3.3 v5 内嵌测试主题启动验证（2026-12-16 18:36）

日志：`E:/项目/.tmp_video_theme_test_boot.log`

测试主题：`.tmp_video_test_theme.json`，v5，包含 13 个视频元素 + 2 个自定义视频图层；视频区改为 `10,44,440×330`、圆角 24，标题/底栏/进度条/时间等也有改动；自定义图层绑定 `video_fit`、`video_list`。

关键行：

```text
theme: Parsing theme JSON v5
theme: Theme background JPEG decoded: 39477 bytes (background)
theme: Video custom layers loaded: 2
theme: Video layout loaded: 13 elements, 2 custom layers
theme: Theme loaded from embedded default, btn=56x8, bg=39477 bytes, home=2x8
theme: Video layout: theme, bg=39477 bytes, custom=2
video: 视频显示区: 440x330 (每帧缓冲上限 290432 bytes)
video_ui: 视频主题已应用: theme, 自定义图层 2, 按钮 64x12
video_ui: 视频背景图已加载: 460x460 (video theme)
video_ui: 视频界面已创建，共 10 个视频（上限 480P，画面=适应，循环=开）
settings: 蓝牙初始化后: internal=188KB largest=124KB psram=14.5MB
```

- 验证了：v5 解析、独立背景 JPEG、自定义图层解析/创建、Z 排序、`video_player_set_view_size()` 动态尺寸日志、视频 UI 初始化、无崩溃。
- **没有**验证：该测试主题下的真实视频播放/帧缓冲分配、视频区动态尺寸的实际画面、自定义图层点击动作；也不会把该测试主题用于正式出厂固件。

### 3.4 编辑器回归验证

- 独立复跑 `node E:/项目/.tmp_video_editor_test.mjs`，结果 **277 passed / 0 failed / 277 total**；日志 `E:/项目/.tmp_video_editor_test_run.log`。
- 覆盖项（摘要）：
  - 视频页 13 个固定元素默认值、topbar 解锁、背景图、`controls=122,198,216×64`、64/12。
  - 拖动/缩放：topbar、title、back、video、tap；tap 不可拖，拖 tap 区域会拖到下层 video；数值编辑；圆角 300→230 钳制。
  - 各元素属性：填充、透明度、文字色/图标色、圆角、模糊、背景上传/移除、导出。
  - 自定义图层：动作表 13 项、添加/复制/隐藏/删除/16 上限、对齐/微调/锁定、z 冲突提示、tap 遮挡返回/列表/设置提示、旧视频页忽略。
  - 导出 v5、导出→导入→再导出一致；异常/旧主题归一化（填充降级、radius/textColor 白名单、旧 v4 视频页忽略、旧主题无 `pages.video` 回退）。
  - 音乐页/首页冒烟；视频状态保留；无 JS 异常/console 问题；截图。
- 截图：
  - `E:/项目/video_page_editor_full.png`（1600×1400，视频页 + 图层列表 + 选中元素属性 + 中央三键区）
  - `E:/项目/.tmp_video_editor_custom_action.png`（自定义图层绑定“切换画面模式”的属性面板）
- 预览上的已知近似（不影响导出/固件）：进度条默认显示为白色胶囊（固件是 30% 轨道 + 90% 指示 + 圆钮）；上拉条预览胶囊透明度/大小是近似；圆形元素右下缩放手柄可能被圆角裁掉，仍可用数值改 W/H。

### 3.5 没有做 / 不能声称已验证的事

- 没有在真实屏幕上人工确认 v5 视频页的像素级视觉/触控；仅启动日志、编辑器截图和代码审查。
- 没有验证 v5 自定义图层在固件中的实际点击动作（`video_fit`/`video_list` 等）；点击处理代码已实现，编辑器有对应动作表。
- 没有在最终内嵌默认 v5 主题下再做一次强制启动（使用的是同 schema 的测试主题；最终默认主题 JSON 已由编辑器测试和哈希一致校验）。
- 没有对动态视频区播放（460×340 → 任意尺寸）的实际帧缓冲分配/等比/铺满/seek 做运行时测试。
- 没有主观验证 buffer 扩容后的流畅度/音频延迟。
- 没有在最终固件上重新播放音乐/视频做长时间稳定性回归；上一次相关验证是此前缓冲区实验/风格改造阶段。最终 v5 改动集中在主题/视频 UI/视频播放器尺寸接口，但仍应做一次回归。
- 没有自动化固件测试框架；固件验证依赖启动日志 + 手工测试。

---

## 4. 功能全景（按用户使用路径）

### 4.1 启动与桌面（首页）

- 开机进入 **S31 桌面**（`home.c`），顶部固定状态栏：标题、Wi‑Fi/蓝牙状态、运行时间。
- 横向滑动页面（`lv_tileview`），默认 2 页、每页 2×2 大磁贴：
  - 第 1 页：文件管理、音乐、视频、设置
  - 第 2 页：无线网络、蓝牙、重新扫描、关于
- 页面/磁贴由 `theme.json` 的 `pages.home` 驱动；首页编辑器可增减页/磁贴、改标题、动作、位置、尺寸、圆角、背景色、文字色、透明度、Z。
- 限制：最多 **6 页 / 32 磁贴**；标题最多 20 字符；状态栏/页指示点/首页背景固定；磁贴图标与字体大小不可调。
- 动作：`none/filemgr/music/video/settings/wifi/bluetooth/rescan/about`。
- 首页磁贴 `opacity=0` 时隐藏并关闭点击；按 Z 排序；支持复制/删除/锁定/六向对齐/键盘微调。
- 文件管理器工具栏第一格「主页」返回桌面；文件管理器根容器可整体隐藏。
- 旧主题缺 `pages.home` 时使用内置默认 2 页/8 磁贴；当前 SD v3 主题无 `pages.home`，因此使用默认首页（启动日志 `home=2x8`）。

### 4.2 文件管理器

- 460×460 单屏列表；工具栏 92px、状态栏 46px；列表支持弹性滚动；右侧「首/上/下」，长按上/下连续翻页。
- 单击文件夹进入；单击文件显示信息；长按弹出二级菜单（打开 / 重命名 / 删除 / 信息）。
- 新建文件夹（弹出键盘；仅 ASCII）；重命名/移动（输入完整路径）；删除（二次确认）；属性/信息。
- 非空文件夹不可直接删除（FATFS 限制），需先清空；条目上限 1000，列表放 PSRAM。
- 状态栏显示条目数与 TF 剩余空间（`esp_vfs_fat_info()`，uint64）。
- `/sdcard/config` 在文件管理器根目录隐藏，防止误删 Wi‑Fi/蓝牙配置。
- 文本/图片预览、文件名滚动/裁剪规则见下。
- 文件管理器缓存回收：关闭预览或离开时释放 JPEG/文本/页表/canvas 缓冲。

### 4.3 文件预览

**文本预览**（.txt/.log/.md/.csv/.json/.ini/.c/.h/.py 等）
- 整个文件预加载 PSRAM（上限 4MB），按屏幕高度预分页，一屏一页（约 13 行）。
- 翻页：单击左/右半屏、上/下滑动、底部上/下一页按钮。
- 文字用固定 420×372 canvas 位图渲染；较大 canvas 在此屏幕 + LVGL 8 上不可靠，故采用一屏一页。
- 打开一屏约 100~160ms。
- 图片查看器：JPEG 用 S31 硬件解码；BMP/PNG 用 LVGL 解码；支持放大/缩小/适应/1:1；软件最近邻缩放；打开时大于显示区自动适应。
- 图片限制：JPEG 文件 ≤8MB、解码输出 ≤8MB（约 400 万像素）；PNG 输出受 PSRAM 限制；300MB 图片打不开是预期。
- 硬件 JPEG 限制：仅 Baseline（不支持渐进式 SOF2）；宽×高须为 8 的倍数（代码会裁掉不足 8 行的部分）；输出按 MCU/128B 对齐；灰度 JPEG 单独路径；仅 YUV 3 分量；输出 ≤8MB。
- 图片显示前需 `lv_img_cache_invalidate_src(NULL)`，否则缓存命中旧图；RGB565 字节序需交换。
- 历史崩溃修复：`modal_close()` 的释放时机、canvas 指针清理、页表越界、标题字体高度；细节见 README “崩溃修复记录”。

### 4.4 设置、下拉快捷面板、Wi‑Fi、蓝牙

- 从顶部（y<40）向下拖 >60px 呼出快捷设置面板；半透明遮罩，点空白或「收起」关闭。
- 面板：亮度 0–100（实时 CO5300 亮度）、全局音量 0–100、网络/蓝牙入口、重新扫描。
- 手势检测使用 `indev->proc.state == LV_INDEV_STATE_PRESSED`，不能用 `lv_indev_get_act()`（定时器中为空）。
- Wi‑Fi STA：扫描 SSID/信号/加密；选择后键盘输入密码连接；状态显示已连接/未连接/IP；连接成功写 `/sdcard/config/wifi.txt`。
- 经典蓝牙（BR/EDR）SPP 扫描/连接/配对（SSP 自动确认；传统 PIN `1234`）；连接成功写 `/sdcard/config/bt.txt`。
- 自动连接：`settings_init()` 读取配置；存在配置则创建 `autoconn` 任务，延迟 3 秒连接 Wi‑Fi/蓝牙；蓝牙密钥由 Bluedroid 存 NVS。
- 蓝牙页/音乐输出选择页顶部显示已保存设备（即使不在扫描结果里）；已连接设备通常不响应 inquiry，属正常。
- 关键实现：IDF 6.1.1 使用 `esp_spp_enhanced_init()`；`CONFIG_BT_SPP_ENABLED=y`；SPP/A2DP/AVRCP 需同时开启；AVRCP 关闭会导致某些耳机连上立即断开。
- 内存坑：`CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=0` 必须保持；否则小对象挤占内部 RAM，Wi‑Fi/LWIP 或蓝牙初始化崩溃。Wi‑Fi 缓冲已压缩（RX 4/16/16、softap 关、socket 4）。
- 设置持久化 `/sdcard/config/settings.txt`：

```ini
brightness=80
volume=100
music_loop=0
video_max_h=480
video_fit=0
video_loop=0
last_music=/sdcard/xxx.mp3
last_music_pos=12345
```

- 旧 `/sdcard/config/video.txt` 的分辨率上限会在首次运行迁移到 settings；旧 `music_volume` 自动迁移到 `volume`。

### 4.5 音乐播放器 / 音乐页

- 播放源：TF 卡递归扫描 `.mp3`、`.wav`、`.flac`（跳过 `/sdcard/config`）；扫描用 `stat()`，只对目录递归。
- 输出：经典蓝牙 A2DP（SBC 44.1kHz 立体声，joint stereo）；无扬声器；SBC 连接状态机在 `music_bt.c`。
- 元数据：ID3v2 `TIT2/TPE1/TALB/TLEN`、APIC 封面；封面可为内嵌 JPEG/PNG、同目录 `cover/folder/album.jpg/png` 或同名图片；PNG 封面临时写 `/sdcard/config/.cover.png` 交 LVGL 读取。
- 歌词：同目录同名 `.lrc`；带时间戳时按进度同步；24px 中文字体；**长句自动换行 + 按折行后的实际高度动态排版**，当前 190px 歌词区约 6 个视觉行；当前行纯白，其他 60% 白；当前行尽量居中；无时间戳整段自动换行；无歌词显示“暂无歌词”。歌词区高度/宽度跟随主题变化。
- 进度：基于 A2DP 已消费 PCM 字节换算；时长来自 ID3 `TLEN` 或首帧码率估算；seek：MP3/WAV 文件偏移定位快，FLAC 从头解码跳过较慢。
- 音乐页 UI（默认主题，可编辑）：
  - 背景：夜空壁纸（默认 55% 不透明度，可从编辑器换图/纯色/模糊）。
  - 左上是 190×190 圆角封面（100% 不透明、无模糊）；右侧 214×190 歌词区；歌名/歌手/专辑位置可调；专辑默认 opacity=0 隐藏。
  - 顶部返回/文档菜单/音符设置按钮由固件固定绘制（位置固定，顶栏 opacity 可调）。
  - 进度条 420×8，时间标签；底部中央三键（上一首/播放暂停/下一首，56px，间距 8，可调）；底栏四侧键（列表/循环/音量/输出，44×44，可调位置/尺寸/透明度/Z，图标固定）。
  - 手势区在封面/标题/歌词区（默认 y 60–330），双击播放/暂停；进度条、底栏、顶栏不在手势区。
  - 播放列表、设置、上拉菜单；保存上次曲目/进度并进入时恢复。
- 自定义图层（音乐页）：最多 16 个形状层；动作 11 项（见主题动作表）。
- 内存/性能：PCM 环形缓冲当前 **256KB**（约 1.49s）；SD 读取块 64KB；worker 栈 10KB 放 PSRAM（不做 flash 操作）；歌曲列表、封面等 PSRAM 动态分配；封面/背景离开页面时释放。
- A2DP/蓝牙坑：不能设置 `pref_mcc`，让协议栈自动协商 SBC；必须初始化 AVRCP CT（否则某些耳机断开）；A2DP 连接 `ESP_ERR_INVALID_STATE` 重试；NVS 必须在 `settings_init()` 前/中初始化；音乐列表静态数组曾吃掉内部 RAM，已改 PSRAM 动态。
- 已知 A2DP 现象：目标耳机未连接时反复重连/FAILED，是环境现象；首次连接偶发失败会自动重连。

### 4.6 视频播放器 / 视频页

- 入口：桌面视频磁贴；视频列表递归扫描 `.avi`/`.mp4`/`.m4v`（跳过 `/sdcard/config`）。
- AVI：MJPEG 硬件 JPEG 解码 + PCM/MP3 音频；按视频区尺寸最近邻缩放；默认 20fps 转换；硬件解码较稳。
- MP4：`esp_extractor` 解封装 + tinyH264 软解 + AAC 解码；仅 Constrained Baseline；默认 460 宽 + 12fps；软件解码性能有限。
- 音频统一推入 `music_player` 的 A2DP 共享环形缓冲；音乐/视频互斥（进入播放会停止对方任务）。
- 视频列表/设置/上拉菜单/错误弹窗为固定样式；蓝牙状态在视频设置页。
- 视频主页面 v5 主题可编辑，元素和动作见第 6、7 节；当前默认布局见 7.1。
- 播放控制：单击画面（约 0.3s 延迟）显示中央 3 个圆形按钮（上一集/播放暂停/下一集），3 秒自动隐藏；双击画面暂停/播放；结束时按钮显示播放图标；无视频时双击打开列表。
- 进度条可拖动：按下暂停并实时预览时间，松手 seek 后恢复；AVI 仅支持 ≤1GB 且带 idx1 索引的拖动；MP4 通过 extractor seek + 关键帧；重播等旧任务退出。
- MP4 音画同步：音频任务先完成打开/seek/解码器初始化但不推 PCM；视频解到目标帧后放行音频并等待就绪，再用当前视频 PTS 重置起播时钟；日志 `MP4 音画起播同步`。
- MP4 迟帧处理：落后 >约 1.5 帧且“读取+H.264”仍小于一帧时间时跳过 I420→RGB565 转换和发布；`MP4 性能:` 每 60 帧输出 显示/丢帧/late/平均/读取/H264/转换。
- 视频区动态尺寸：`video_player_set_view_size(w,h)` 在主题应用时设置；`calc_fit` 使用运行时尺寸；三块帧缓冲按需分配，容量不足时重新分配；PPA 输出检查使用当前容量；离开视频页或互斥停止时释放。
- 设置：分辨率上限 240/360/480/720、适应/铺满、循环；在视频上拉菜单切换并保存；超限拒绝播放并提示。
- 蓝牙状态移入视频设置页。

### 4.7 布局编辑器（`tools/layout_editor.html`）

三个页签，默认主题即当前固件 v5 布局：

**首页**
- 增减页面（1–6）、磁贴（最多 32）；切页编辑；标题/动作/所在页/X/Y/W/H/圆角/背景色/文字色/透明度/Z；复制/删除/锁定/六向对齐/方向键 1px（Shift=10px）。
- 状态栏和底部页指示点固定；首页背景固定深色；无背景图/图标/字体大小编辑。

**音乐页**
- 17 个固定元素：`background/topbar/cover/title/artist/album/lyrics/tap/slider/pos/dur/grabber/controls/side_list/side_loop/side_volume/side_output`。拖动/缩放/透明度/Z/填充/背景图/模糊等；顶部返回/菜单/设置按钮固定。
- 自定义图层最多 16 个，形状层 + 11 项音乐动作。
- 页面背景支持默认/纯色/渐变/程序图案/图片；非背景元素支持受限填充（音乐页仍保留现有规则，但固件对渐变/图案/非背景图片的支持有限，README 有说明）。

**视频页（v5 新增，极致自由编辑）**
- 13 个固定元素：`background/topbar/title/back/list/settings/video/bottom/slider/grabber/pos/tap/controls`。`background` 位置尺寸锁定但可换图/纯色/透明度/模糊；`tap` 不可拖动只能改数值；其余（含 topbar、title、back/list/settings、video、bottom、slider、grabber、pos、controls）可拖动/缩放/改值。
- `topbar` 是独立玻璃面板，不再是固定容器；标题/返回/列表/设置是独立图层；`bottom` 也是独立玻璃面板；进度条/时间/上拉条独立。
- 圆角：`topbar`（0）、`video`（18）、`bottom`（22）；文字色：`title/pos`；图标色：`back/list/settings`（CSS mask 预览 + 固件 `img_recolor`）；图标按钮填充圆形底色；视频区填充黑边/底色；进度条/上拉条纯色。
- 填充限制：背景默认/纯色/图片；其余支持填充元素默认/纯色；`title/pos/tap/controls` 无填充区；视频页不提供渐变/图案/非背景图片；模糊只有背景。
- 自定义图层：最多 16 个，视频动作 13 项；`Z` 需 > `tap.z`（默认 40）才能接收点击。
- 导入 `version < 5` 的旧主题：整个旧 `pages.video` 忽略，用新默认视频布局；音乐/首页照常导入。`version >= 5` 但缺新元素时才用 BASE 默认补齐。
- 导出 `version: 5`；默认主题中视频背景是音乐背景的深拷贝（独立 Base64），音乐/首页结构不变。
- 按钮图标/按钮动作字段仍保留在 JSON，但固件不应用（音乐/视频均如此）；视频列表/设置/菜单/错误弹窗不在此编辑器内编辑。
- 背景图加载/导出：背景 JPEG Base64；上传 PNG 导出时强制转 JPEG（质量 0.85）；按元素尺寸裁切/缩放；不放大；图太大时注意 JSON ≤2MB 上限。
- 预览近似与限制：见 3.4、11.3。

---

## 5. 系统架构与启动流程

### 5.1 `app_main()` 初始化顺序（`main/main.c`）

1. 上电/基础初始化（NVS 等由相关模块处理；`settings_init()` 内初始化 NVS）。
2. 配置 LCD EN、SPI2 QSPI（40MHz）、CO5300 面板、亮度（默认 80%）、CST820 触摸 I2C；触摸不可用时 warning 继续。
3. 配置 PSRAM 绘制缓冲（1/5 屏，2 块，64B 对齐）并注册 LVGL 显示驱动、输入驱动、tick 定时器、LVGL 任务（10KB 内部栈、优先级 2）和 `lvgl_mux`。
4. 在持有 LVGL 锁时依次调用：

```text
filemgr_init()       // 挂载 TF 卡（/sdcard），构建文件管理器 UI（根容器隐藏）
appcfg_init()        // 读取 /sdcard/config/settings.txt
app_set_brightness() // 应用亮度
music_player_set_volume() // 应用全局音量
home_init()          // theme_init()，构建桌面，显示桌面
settings_init()      // 快捷设置、WiFi/BT、NVS、自动连接
music_ui_init()      // 构建音乐页（内部再次 theme_init，幂等）
video_ui_init()      // theme_init()，构建视频页、应用 v5 主题、加载背景、初始化视频扫描
```

5. 之后通常由 LVGL 主循环、各页面定时器、解码任务、Bluetooth/A2DP 状态机和自动连接任务驱动。

- **`theme_init()` 幂等**：第一次调用加载主题，后续直接返回；`home_init` / `music_ui_init` / `video_ui_init` 都调用它，确保最早可用的初始化者加载。
- 启动日志中 `video_ui` 初始化发生在音乐 UI 之后；当前测试/最终启动约 4.7s 完成所有 UI 初始化，蓝牙约 7.3s 初始化完成。

### 5.2 页面/层级结构

- `home`：独立 Tileview 全屏页面。
- `filemgr`：根容器 `s_root`，可整体隐藏；启动时创建但默认由 home 显示。
- `music_ui`：全屏 `s_page` + 顶部的播放列表/设置/菜单等覆盖层。
- `video_ui`：全屏 `s_page` 主播放页；**顶层独立页面**：视频列表 `s_list_page`、视频设置 `s_set_page`、上拉菜单 `s_menu`、错误弹窗 `s_msg`；视频主页面内元素按 Z 排序；列表/设置/菜单/错误弹窗在它们之上。
- `settings`：下拉快捷设置/无线网络页/蓝牙页等覆盖层。
- 所有页面共享一个 LVGL 锁；触摸事件由 LVGL 任务分发；视频/音乐定时器只刷新可见页面。

### 5.3 主题数据流

```text
main/theme.json (embedded) 或 /sdcard/theme.json
        │
        ▼
theme.c: theme_init()
  ├─ set_defaults()  (music/home/video defaults)
  ├─ parse music elements / home / video (v5 only) / background JPEGs
  └─ theme_music_get() / theme_home_get() / theme_video_get()
        │
        ├─ home.c: pages.home → Tileview tiles
        ├─ music_ui.c: elements → widget geometry/style; custom layers; z order
        └─ video_ui.c: 13 elements → widgets; custom layers; z order; background
```

### 5.4 音乐音频链路

```text
TF MP3/WAV/FLAC
  → music_player decode worker (ID3/LRC etc.)
  → 44.1kHz stereo PCM ring (256KB, PSRAM)
  → A2DP SBC consumer (music_bt.c)
  → 蓝牙耳机/音箱
视频音频（AVI PCM/MP3、MP4 AAC）也推入同一 PCM ring → A2DP
```

- 音乐/视频互斥：视频开始前 `music_ui_stop_playback()`，音乐开始前 `video_ui_stop_playback()`；播放任务退出后再释放/复用资源。
- 进度、音量、暂停接口在 `music_player`/`music_bt` 中；seek 与状态同步见 README。

### 5.5 视频解码/显示链路

```text
video_player.c
  AVI: RIFF → MJPEG hardware JPEG → nearest scale → 3×frame buffer
  MP4: extractor → tinyH264 (I420) → RGB565 convert/PPA → 3×frame buffer
  audio: PCM/MP3 or AAC → music_player_push_pcm() → A2DP
        │
        ▼
video_ui.c video_tick (30ms poll only while page visible)
  video_player_poll_frame() → lv_img_set_src(s_img) in s_video_area
```

- `video_player_set_view_size(w,h)` 决定输出目标尺寸；默认 460×340；可在主题应用时改为其他尺寸。
- 3 块帧缓冲按需分配（首次播放），离开视频页/互斥停止时释放；尺寸变化后按容量重新分配。
- 所有视频解码/转换在 `video_player` 内部任务；UI 仅取最新帧，不阻塞解码。

### 5.6 LVGL/A2DP/内存关键约束（先读）

1. **任何可能执行 flash/NVS 操作的任务，栈必须放内部 RAM**（LVGL 任务、自动连接任务、Bluedroid 栈等）。曾把 LVGL 栈放 PSRAM，结果在蓝牙/NVS 初始化时 `assert failed: spi_flash_disable_interrupts_caches_and_other_cpu` 重启。
2. `CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=0` 是刻意设置：小对象也走 PSRAM；改回非 0 会导致内部 RAM 被 LVGL 小对象占满，Wi‑Fi/LWIP、蓝牙初始化失败。
3. `CONFIG_SPIRAM_MALLOC_RESERVE_INTERNAL=32768` 保留内部块；不要为了“省 PSRAM”把它调大到挤占内部 RAM。
4. 任何从 PSRAM 直接 DMA 的路径需要 `psram_dma_direct`（当前仅显示 SPIIO 显式启用）和正确的对齐/容量；其他外设 DMA 缓冲需按各自的内部 RAM 要求。
5. 修改 `sdkconfig.defaults` 不会自动更新已有 `sdkconfig`；要同步改 `sdkconfig` 或重新生成。当前实际 `sdkconfig` 的 target 为 `esp32s31`，而 defaults 里同时残留 `esp32s3` 与 S31 段。
6. `main/theme.json` 是内嵌主题，编译时嵌入；SD 主题优先。
7. 解码/大缓冲/对象尽量 PSRAM；但会触发 flash/NVS 的回调栈、BT/Wi‑Fi 控制栈、ISR 仍必须内部 RAM。

---

## 6. 主题系统 v5（重点，后续改动最可能碰这里）

### 6.1 加载顺序与失败行为

`theme_init()` 尝试：

1. `/sdcard/theme.json`
2. `/sdcard/theme/theme.json`
3. 内嵌 `main/theme.json`（`_binary_theme_json_start`）

- JSON 解析最大 2MB，嵌套最大 32 层；`theme.c` 是一个自带的轻量 JSON 解析器，不依赖外部库。
- 任一有效主题加载成功后停止；解析失败会尝试下一个。日志 `theme:` 前缀。
- **music 页必需**元素缺失（除后加的 `side_*` 可选）会导致该主题加载失败。
- **home 页可选**：缺失/非法时保持默认 2 页/8 磁贴。
- **video 页可选，且只有 `version >= 5` 才解析**：
  - 缺失、非法、旧 v3/v4 的旧视频节 → 保持默认视频布局，`video.loaded=false`；视频背景回退到音乐主题背景图。
  - 解析成功 → `video.loaded=true`，视频元素/自定义层/背景生效。
- 视频 `background` 的 JPEG 独立解码到 `theme_video_t.background_jpeg`；音乐背景独立解码到 `theme_music_t.background_jpeg`。两者都放在主题静态结构中（约 39,477B/张，当前默认主题两张同一张图）。
- 旧主题 v3/v4 的 `pages.video` 是旧编辑器产物（7 元素、84/22 按钮、纯色背景），从未被旧固件应用过；当前固件直接忽略，避免旧配置带偏新 UI。
- 未知动作 ID → `THEME_ACTION_NONE`；音乐/视频按钮 `buttonIcons`/`buttonActions` 若为非默认，会在日志输出“未实现”警告，但不会导致加载失败。

### 6.2 通用元素字段与填充矩阵

`theme_elem_t`（音乐/视频固定元素共用）：

| 字段 | 说明 |
|---|---|
| `x/y/w/h` | 像素坐标/尺寸，0..460（w/h 至少 1）；绝对 TOP_LEFT |
| `z` | 0..1000；越大越靠上 |
| `opacity` | 0..100；0 通常隐藏/关闭点击 |
| `blur` | 0..20；目前音乐封面/背景、视频背景使用 |
| `fill.type` | `default` / `solid` / `gradient` / `pattern` / `image`（不同元素支持范围不同） |
| `fill.color` | `#RRGGBB` |
| `fill.fit` | `cover/contain/stretch/tile`（背景图使用 cover 裁切） |
| `has_image` | 背景图是否有效（解析后） |
| `radius` | 视频固定元素圆角（仅 topbar/video/bottom 生效） |
| `textColor` | 视频标题/时间文字色、返回/列表/设置图标色 |

**视频页填充矩阵**

| 元素 | 支持填充 | 说明 |
|---|---|---|
| `background` | default / solid / image | image 为 JPEG；可调不透明度/模糊；背景位置尺寸锁定在编辑器，但解析器会读取 x/y/w/h 用于图/纯色 |
| `topbar` | default / solid | default 回退深色 `#0d1117`，再乘元素 opacity |
| `bottom` | default / solid | 同上；固定 1px 白色 10% 边框 |
| `video` | default / solid | 默认黑色；即黑边/底色；opacity=0 隐藏画面区 |
| `slider` | default / solid | default 白色；纯色用于轨道/指示/圆钮，轨道 30%、指示 90%、圆钮 100% |
| `grabber` | default / solid | default 白色胶囊 40% alpha；纯色为指定色；胶囊按框比例缩放（默认 72/140 × 6/22） |
| `back/list/settings` | default / solid | 圆形图标按钮底色；default 透明；图标色由 textColor 控制（`img_recolor`） |
| `title/pos` | 无 | 仅位置/尺寸/透明度/文字色；label 尺寸由主题控制 |
| `tap` | 无 | 仅 x/y/w/h 与 z；opacity/blur 不生效（编辑器仍显示通用字段） |
| `controls` | 无 | 位置/透明度；宽高由 `btnSize/btnGap` 推导；按钮图标/动作固定 |

> 编辑器已按上述限制隐藏/禁用不支持项；导入旧/异常主题时会归一化（见 6.7）。

### 6.3 首页（`pages.home`）

```json
"home": {
  "pageCount": 2,
  "elements": {
    "home_tile_1": {
      "kind": "home_tile", "title": "文件管理", "page": 0,
      "x": 12, "y": 60, "w": 210, "h": 160, "z": 10,
      "opacity": 100, "radius": 22,
      "fill": {"type": "solid", "color": "#1f6feb"},
      "textColor": "#e6edf3",
      "action": {"id": "filemgr", "desc": "文件管理"},
      "name": "文件管理", "locked": false
    }
  }
}
```

- `pageCount` 1..6（默认 2）；`page` 0 基；最多 32 个 `home_tile`。
- 默认：第 1 页文件管理/音乐/视频/设置（颜色 #1f6feb/#8250df/#d29922/#2da44e），第 2 页无线网络/蓝牙/重新扫描/关于（#1f6feb/#bf8700/#1f883d/#6e7681），x=12/238，y=60/236，210×160，z=10..80。
- `opacity=0` 隐藏并关闭点击；`z` 排序；标题最多 20 字符；`name/locked/blur` 仅编辑器；`fill` 纯色。
- 动作：`none`、`filemgr`、`music`、`video`、`settings`、`wifi`、`bluetooth`、`rescan`、`about`。
- 固件：Tileview 横向分页；顶部状态栏、底部页指示点固定；旧主题缺 section 用默认；无法编辑状态栏/指示点/背景图/磁贴图标/字体。

### 6.4 音乐页

固定元素（17 个）：`background / topbar / cover / title / artist / album / lyrics / tap / slider / pos / dur / grabber / controls / side_list / side_loop / side_volume / side_output`。

- 可选 `side_*` 4 个；旧主题缺失仍用默认坐标。默认：side_list 34,400、side_loop 86,400、side_volume 330,400、side_output 384,400，44×44，z=131..134；opacity=0 隐藏并关闭点击。
- 默认音乐布局（内嵌主题）：背景 460×460、opacity 55；封面 18,54,190×190；歌词区 228,54,214×190；进度条 20,342,420×8；pos/dur 20/390,354；controls 138,394,184×56（按钮 56/间距 8）；topbar 固定按钮位置 14,10（44）、370,12（40）、412,12（40）；顶栏旧标题/BT/桌面按钮隐藏。
- 音乐页背景图：JPEG Base64；硬件解码 + 双线性 cover 裁切；离开音乐页释放；进入时按需解码。
- 音乐页 `fill`：背景/歌词支持图片/纯色；歌词 `fill.type=image` 且 image 为空按透明；自定义层默认透明/纯色。
- 音乐自定义层（最多 16）：字段同 6.6；动作 ID：`none`、`home`、`music_list`、`music_menu`、`music_settings`、`loop_cycle`、`volume`、`bluetooth`、`prev`、`play_pause`、`next`。
- 顶部返回/菜单/设置位置固定（与旧说明一致）；顶栏 opacity 作用于这些按钮；底栏四键可调位置/尺寸/透明度/Z，图标/动作固定。
- 按钮图标/动作字段（`buttonIcons/buttonActions`）：保留 JSON，但固件音乐页不用（使用内置线框图标和固定动作）；非默认会在日志中警告。
- 细节与坑见 README 音乐/歌词/蓝牙部分。

### 6.5 视频页 v5（13 个固定元素）

**JSON 顶层示例骨架**

```json
"pages": {
  "video": {
    "btnSize": 64,
    "btnGap": 12,
    "elements": {
      "background": {"kind": "background", "x": 0, "y": 0, "w": 460, "h": 460, "z": 0, "opacity": 55, "blur": 0, "locked": true, "fill": {"type": "image", "color": "#0d1117", "fit": "cover", "image": "data:image/jpeg;base64,..."}},
      "topbar": {"kind": "topbar", "x": 0, "y": 0, "w": 460, "h": 40, "z": 20, "opacity": 40, "radius": 0, "fill": {"type": "solid", "color": "#0d1117"}},
      "title": {"kind": "text", "x": 54, "y": 8, "w": 300, "h": 28, "z": 21, "opacity": 100, "textColor": "#ffffff"},
      "back": {"kind": "iconbutton", "x": 10, "y": 2, "w": 36, "h": 36, "z": 22, "opacity": 100, "textColor": "#ffffff", "fill": {"type": "solid", "color": "#253b5c"}},
      "list": {"kind": "iconbutton", "x": 370, "y": 2, "w": 36, "h": 36, "z": 23, "opacity": 100, "textColor": "#ffffff", "fill": {"type": "default"}},
      "settings": {"kind": "iconbutton", "x": 414, "y": 2, "w": 36, "h": 36, "z": 24, "opacity": 100, "textColor": "#ffffff", "fill": {"type": "default"}},
      "video": {"kind": "video", "x": 0, "y": 40, "w": 460, "h": 340, "z": 5, "opacity": 100, "radius": 18, "fill": {"type": "solid", "color": "#000000"}},
      "bottom": {"kind": "panel", "x": 0, "y": 380, "w": 460, "h": 80, "z": 25, "opacity": 50, "radius": 22, "fill": {"type": "solid", "color": "#0d1117"}},
      "slider": {"kind": "slider", "x": 8, "y": 386, "w": 444, "h": 16, "z": 30, "opacity": 100, "fill": {"type": "default"}},
      "grabber": {"kind": "grabber", "x": 160, "y": 438, "w": 140, "h": 22, "z": 31, "opacity": 100, "fill": {"type": "default"}},
      "pos": {"kind": "text", "x": 16, "y": 406, "w": 160, "h": 20, "z": 32, "opacity": 80, "textColor": "#ffffff"},
      "tap": {"kind": "tap", "x": 0, "y": 40, "w": 460, "h": 340, "z": 40, "opacity": 100},
      "controls": {"kind": "controls", "x": 122, "y": 198, "w": 216, "h": 64, "z": 50, "opacity": 100}
    }
  }
}
```

**默认值表**

| id | kind | x,y | w×h | z | opacity | 其他默认 | 备注 |
|---|---|---|---:|---:|---:|---|---|
| background | background | 0,0 | 460×460 | 0 | 55 | locked；fill image（与音乐同图）+ color #0d1117；blur 0 | 位置尺寸锁定，可改图/纯色/透明度/模糊 |
| topbar | topbar | 0,0 | 460×40 | 20 | 40 | radius 0；fill solid #0d1117 | 独立玻璃面板 |
| title | text | 54,8 | 300×28 | 21 | 100 | textColor #ffffff | 当前视频文件名；初始“视频” |
| back | iconbutton | 10,2 | 36×36 | 22 | 100 | textColor #ffffff；fill solid #253b5c | 返回桌面 |
| list | iconbutton | 370,2 | 36×36 | 23 | 100 | textColor #ffffff；fill default | 打开视频列表 |
| settings | iconbutton | 414,2 | 36×36 | 24 | 100 | textColor #ffffff；fill default | 打开视频设置 |
| video | video | 0,40 | 460×340 | 5 | 100 | radius 18；fill solid #000000 | 动态播放器目标尺寸 |
| bottom | panel | 0,380 | 460×80 | 25 | 50 | radius 22；fill solid #0d1117 | 底部玻璃面板 |
| slider | slider | 8,386 | 444×16 | 30 | 100 | fill default（白） | 进度条 |
| grabber | grabber | 160,438 | 140×22 | 31 | 100 | fill default（白 40% 胶囊） | 上拉菜单条 |
| pos | text | 16,406 | 160×20 | 32 | 80 | textColor #ffffff | 当前时间/总时长 |
| tap | tap | 0,40 | 460×340 | 40 | 100 | 仅数值可编辑 | 手势有效区 |
| controls | controls | 122,198 | 216×64 | 50 | 100 | btnSize 64/btnGap 12 | 宽高派生，位置可调 |

**按钮/图标固定关系**
- 顶部三个图标固定：back=`mi_back`、list=`mi_doc`、settings=`mi_note`；只能改位置/大小/底色/图标色/透明度/Z；图标本身不可换。
- 中央三键固定：上一集、播放/暂停、下一集；图标固定 `mi_prev`/`mi_play`/`mi_pause`/`mi_next`；`buttonIcons`/`buttonActions` JSON 字段不应用。
- 视频播放时标题实时更新为文件名；蓝牙状态在视频设置页（`s_bt_lbl`），不在主顶栏。

### 6.6 自定义图层与动作

`kind:"custom"` 元素（音乐页/视频页各最多 16 个，互不共享计数）：

| 字段 | 说明 |
|---|---|
| `shape` | `rect` / `rounded` / `circle` / `line` |
| `x/y/w/h`、`z`、`opacity`、`radius` | 位置/尺寸/层级/透明度/圆角（仅 rounded 使用，圆形/线条整圆端） |
| `fill` | `default` 透明 或 `solid` + `color` |
| `border` | `width` 0..20、`color` |
| `action` | `{id, desc}`；见下表 |
| `visible` | false 时隐藏并关闭点击 |
| `locked`/`name` | 仅编辑器使用 |

- 动作层必须 **Z 高于当前页 tap.z** 且与其重叠时才能接收点击：音乐 tap 默认 120，视频 tap 默认 40；否则点击被手势区拦截（编辑器会提示）。点击命中区是矩形；圆形/圆角仅外观。
- 隐藏/`opacity=0` 时固件隐藏且清除点击；没有动作的层也清除 `CLICKABLE`。至于清除后是否完全穿透到下层，属于 LVGL 命中测试行为，当前未做专门实机测试，若要依赖此行为请先验证。
- 自定义层和固定层一起按 Z 排序；音乐/视频页内的弹层、列表、设置、菜单、错误弹窗在顶层，仍会覆盖它们。
- 不支持自定义文字/图片/图标、渐变/图案填充。

**动作 ID 总表**

| 适用范围 | ID | 行为 |
|---|---|---|
| 通用 | `none` | 无操作 |
| 通用 | `home` | 返回桌面 |
| 通用 | `bluetooth` | 打开蓝牙音频输出页 |
| 通用 | `prev` / `play_pause` / `next` | 上一首/播放暂停/下一首（视频页为上一集/播放暂停/下一集） |
| 通用 | `loop_cycle` | 音乐：循环模式循环；视频：循环播放开关切换 |
| 音乐 | `music_list` / `music_menu` / `music_settings` | 打开播放列表/音乐菜单/音乐设置 |
| 音乐 | `volume` | 打开音乐音量面板 |
| 视频 | `video_list` / `video_menu` / `video_settings` | 打开视频列表/上拉菜单/视频设置 |
| 视频 | `video_fit` | 切换画面模式（适应/铺满），保存 `video_fit` |
| 视频 | `video_res` | 循环切换分辨率上限 240→360→480→720，保存 `video_max_h` |
| 视频 | `volume` | 打开顶部快捷设置面板 |
| 视频 | `bluetooth` | 打开蓝牙音频输出页 |

- 编辑器按当前页给出对应动作列表（音乐 11 项、视频 13 项）；跨页非法动作导入时归一化为 `none`。
- 自定义动作点击处理：`music_ui.c` 的 `custom_layer_event_cb`、`video_ui.c` 的 `video_custom_event_cb`。
- 未实现：中央三键 `buttonAction` 覆盖、按钮自定义图标、底栏四侧键图标/动作自定义。

### 6.7 解析器/加载器实现要点（`theme.c`）

- `set_defaults()` 填充音乐/首页/视频默认值；`video_set_defaults()` 会清零视频块、设 `btn_size=64/btn_gap=12`、`loaded=false`。
- `parse_elem_common()` 解析几何、opacity/blur/radius/textColor/fill；背景图的 JPEG 从 Base64 解码（`b64_decode`）到对应 `background_jpeg`；非背景元素的图片填充只警告不生效。
- 背景图只接受 `data:image/jpeg` / `data:image/jpg`（Base64）；PNG 背景在编辑器导出时已强制 JPEG。
- `parse_action()` 数组顺序与 `theme_action_t` 一致；新增视频动作追加在原有音乐动作之后（不要改旧枚举顺序，避免旧 JSON 动作错位）。
- `parse_video_section()`：
  - `btnSize` 32..140、`btnGap` 0..80；
  - 对 13 个固定元素，存在就解析，缺失用默认；
  - 扫描 `kind:"custom"` 图层（跳过固定元素名），最多 16；不认识的元素忽略；
  - `video.loaded=true`，日志 `Video layout loaded`。
- `load_from_text()` 中视频节只有在 `theme_ver >= 5` 时解析；旧版本忽略并日志；video 无效时仅警告并保留默认视频布局，不会让整个主题加载失败。
- 失败清理：`background_jpeg` 和 `video.background_jpeg` 都会释放；`out->video.loaded=false`。
- `theme_*_get()` 均返回静态 `s_theme` 内指针，生命周期到程序结束。`theme_init()` 幂等，优先 SD；SD 失败才内嵌。
- 主题结构变大（约增加视频元素 + 16 视频自定义层的静态空间），内部堆实测较 v4/旧版少约 4KB；需注意内部 RAM 余量。

### 6.8 编辑器归一化/导入导出规则（`layout_editor.html`）

- 导出 `version: 5`，`pages: { music, video, home }`。
- 图片压缩：背景/图层图片按元素尺寸 cover 裁切/等比缩小；图标缩到按钮尺寸；不放大、小图保持；JPEG 0.85；重编码变大则保留原图。背景图在导出时强制 JPEG；视频背景仅在 `fill.type=image` 时保留；切到纯色/默认会去除残留 image/fit（避免 52KB 无用 Base64）。
- 视频固定元素的 **仅白名单字段保留**：
  - `radius` 仅 `topbar/video/bottom`
  - `textColor` 仅 `title/pos/back/list/settings`
  - 非 `background` 的 `blur` 强制归零
  - 不支持的填充归一化：`background` 允许 default/solid/image；其余支持填充元素允许 default/solid；`title/pos/tap/controls` 强制 default（保留 color）。不支持的 fill 类型降级为 solid（有 color）或 default（保留 color）。
- 视频/音乐 `buttonIcons`、`buttonActions` 保留在 JSON 中，仍按原逻辑导入导出；固件不应用。
- 自定义图层：`kind:"custom"` 在音乐/视频均可导入；最多 16；动作按页面动作表校验；超过上限/未知/固定 ID 冲突忽略并提示。
- 旧主题：`version < 5` 的 `pages.video` **整体忽略**，用 BASE 默认视频页；音乐/首页照常导入。`version >= 5` 缺新元素才用 BASE 补齐。
- 背景图上传/移除：视频背景独立（`pages.video.background.fill.image`），音乐背景独立；视频背景初始为音乐背景的深拷贝（Base64 相同但独立保存）。
- 默认状态：`BASE.video` 的 13 个元素、默认 `btnSize=64/btnGap=12`；`background` 初始从 `BASE.music.background.fill` 深拷贝并设 opacity 55/locked/blur 0；`initVideoBase()` 在初始化时执行。
- 导入/导出的空 `image`、默认 fill 等已做归一化；旧版本（v3/v4）视频页不会泄漏到 v5 导出。

### 6.9 默认主题与迁移

- `main/theme.json` = 编辑器默认状态导出，v5，120,692 B；与 `E:/项目/video_theme_v5_default.json` 哈希一致。
- 默认主题的 music/home 部分与 v4 备份逐字段一致（编辑器回归已验证）；只有版本、视频页是新增。
- 当前 SD 主题 v3 是旧主题（旧 `pages.video`，无 `pages.home`）；最终固件忽略旧视频节并使用默认视频布局/音乐背景回退；首页使用默认 2 页。
- **要把编辑器里的视频自定义部署到设备，必须用 v5 主题覆盖 SD 文件并重启**；仅保存编辑器/保存默认主题文件不会自动推到设备。
- 若编辑器默认布局改变：重新运行编辑器测试或手动导出，得到新的 `.tmp_video_default_theme.json`，复制为 `main/theme.json`，**重新 build + flash**（内嵌主题变了）；若要上 SD，直接拷新 JSON 并重启。
- 视频页 v5 解析只在 `version >= 5`；不要手动把版本写回 4 又期望视频页生效。

---

## 7. 视频页 v5 实现细节（`video_ui.c` / `video_player.c`）

### 7.1 默认布局与显示

- 屏幕 **460×460**；默认布局见 6.5 表。
- 顶栏面板/标题/三个按钮独立；标题是当前视频文件名（初始“视频”），`LV_LABEL_LONG_DOT`，宽度 300。
- 视频区 `s_video_area` 初始 460×340、y=40、圆角 18、裁切圆角；内部 `s_img` 居中显示帧，`s_info_lbl`（分辨率/帧率/音频信息）在左下。
- 底部面板 460×80、y=380、圆角 22、opacity 50、1px 白色 10% 边框；slider/time/grabber 为独立层。
- 中央控制浮层：按钮 64、间距 12；初始 216×64；中心位置 122,198；默认隐藏，单击画面约 320ms 后显示，3 秒无操作隐藏；双击暂停/播放；无视频双击打开列表。
- 顶部图标：back 返回桌面、list 打开视频列表、settings 打开视频设置；视频设置里显示蓝牙音频状态。
- 列表/设置/上拉菜单/错误弹窗固定；列表/设置背景共用 `s_bg_list`/`s_bg_set`（视频背景图按 80% 主不透明度；纯色时共用底色）。

### 7.2 构建顺序与主题应用

1. `build_page()` 创建：背景占位图、topbar、title、back/list/settings、video_area、info label、bottom、slider、pos、grab、tap、controls、列表/设置/菜单页面。
2. `build_list_page()` / `build_settings_page()` / `build_menu()` / `build_tap_area()` / `build_controls()`。
3. `video_apply_theme()`：
   - 应用 topbar/title/icons/video/bottom/slider/grabber/pos/tap/controls 的位置、尺寸、填充、透明度、圆角、文字/图标色；
   - 设置背景图元素 z（如自定义层）与 `video_player_set_view_size()`；
   - 构建视频自定义图层；
   - `video_apply_z_order()` 排序；
   - 日志 `视频主题已应用: ...`。
4. `video_bg_load()`：解析/回退背景图，解码并按需应用模糊；设置背景图、视频背景、列表/设置背景、页面底色。
5. 后续 `video_ui_show()` 会再调用 `video_bg_load()`（幂等）并显示页面。

- 背景图/视频背景缓存：视频背景仅在初始化时解码一次，三页共享，约 0.4MB PSRAM；列表/设置图片透明度为主背景的 80%。
- 旧主题无 `pages.video`：`video.loaded=false` → 默认布局 + 音乐背景回退；若视频主题已加载但没有背景图（纯色/默认），列表/设置底色随背景色混合，不再回退音乐背景。
- `video_bg_load()` 纯色：`base_col = blend(#0d1117, fill_color, opacity)`；页面/列表/设置背景使用该底色；图像不显示。
- 实际背景图：`music_cover_decode_jpeg` + `music_cover_scale_fill`（按背景元素 w/h），可选 `music_cover_blur_inplace`；图像显示位置=background 的 x/y，大小=缩放后 w/h；主图 opacity=背景 opacity，列表/设置=80%。

### 7.3 Z 排序与层级

- 参与排序的 13 个固定元素（如果对象存在）+ 视频自定义层：按 `z` 升序 `lv_obj_move_foreground()`。
- 默认顺序：背景 0 → 视频区 5 → 顶栏面板 20 → 标题 21 → 返回 22 → 列表 23 → 设置 24 → 底部面板 25 → 进度条 30 → 上拉条 31 → 时间 32 → 手势区 40 → 控制浮层 50 → 自定义层（通常 51+）。
- 注意：`tap` z=40 高于顶栏按钮（22–24）和底部面板/进度条/时间/上拉条；默认不重叠，但若移动 `tap` 覆盖它们，会拦截点击（编辑器有提示/错误）。`controls` z=50 高于 tap，所以中心三键仍可点击。视频自定义动作层 z 必须 > tap.z。
- 隐藏/透明度 0：面板/标题/图标/视频区/滑块/上拉条等按主题处理；图标/上拉条在 opacity=0 时会清除点击；`controls` opacity=0 时 `ctrl_show()` 直接不显示。
- 顶栏/底栏面板 `lv_obj_clear_flag(CLICKABLE)`，不会拦截点击。

### 7.4 外观规则（逐元素）

- **topbar/bottom**：纯色或默认（默认=#0d1117），整体 opacity 作用在面板上；bottom 固定 1px 白色 10% 边框；圆角可调。
- **title/pos**：文字颜色由 `textColor`；整体 opacity；宽高来自元素；顶层用 CJK 24，时间用 Montserrat 16；标题自动省略。
- **back/list/settings**：圆形按钮；`fill` 为 solid 时圆形底色，默认透明；`textColor` 通过 `lv_obj_set_style_img_recolor` 给白色图标着色；图标本身固定。
- **video**：背景填充黑边；`radius` 圆角裁切；`opacity` 作用于整个视频区；填充/圆角/位置/大小都生效；动态视图尺寸由 `video_player_set_view_size` 设置。
- **slider/grabber**：默认白色；纯色时按颜色应用于 slider 轨道/指示/圆钮或 grabber 胶囊；grabber 胶囊按框尺寸等比缩放（默认 72×6）。
- **controls**：按钮大小/间距由 `btnSize/btnGap` 派生；位置 x/y 生效；容器 opacity 生效；按钮视觉/图标固定。
- **tap**：只更新位置/尺寸；opacity/blur 不应用。
- 任何元素 `opacity=0` 基本上隐藏或用透明；面板等有显式 hidden 处理。图标按钮隐藏时禁用点击。背景图不可见/opacity=0 时页面使用底色。

### 7.5 视频列表 / 设置 / 菜单 / 错误弹窗

- 这三类仍是固定样式，不读取 v5 主视频页元素；它们共享视频背景图/底色：
  - 列表：固定顶部返回、标题、圆角玻璃行；打开时重建列表；点击行播放并隐藏列表。
  - 设置：固定顶部返回/标题、玻璃卡片、蓝牙音频输出、蓝牙状态、提示。
  - 上拉菜单：固定面板、列表/设置入口、适应/铺满、循环、分辨率上限；打开时隐藏控制浮层。
  - 错误弹窗：全屏暗背景 + 居中玻璃卡片 + 关闭按钮（由 `show_msg()` 创建）。
- 上拉菜单通过底部上拉条/手势呼出；视频页顶部右侧 list/settings 图标直接打开对应页面。
- 蓝牙状态 `s_bt_lbl` 在视频设置卡片中；`video_tick()` 约每 1 秒更新一次（不是 30ms 刷新）。

### 7.6 动态视频区与帧缓冲

- `video_player_set_view_size(w,h)`：限制 1..460；更新 `s_view_w/s_view_h`、`s_fb_alloc_bytes = align128(w*h*2)`；日志 `视频显示区: WxH (每帧缓冲上限 N bytes)`。
- 默认 460×340：单帧 312,832 B，3 块约 938,496 B（0.9MB）；测试主题 440×330：单帧 290,432 B。
- 3 块帧缓冲按需在首次播放分配；`s_fb_cap[3]` 记录容量；尺寸变化后容量不足会释放重建；离开视频页或互斥停止时 `video_player_release_frame_buffers()` 释放；`s_fb_cap=0`。
- `calc_fit` 使用运行时 `s_view_w/s_view_h`；等比/铺满都按当前视频区计算；MP4/AVI 帧输出尺寸随之变化。
- PPA 路径检查 `out_sz <= s_fb_alloc_bytes`；不满足时回退软件转换；硬解 MJPEG 后续缩放用 `scale_rgb565`。
- 未在运行时验证：主题修改后实际播放、动态尺寸下的 seek/性能/内存。需要实机跑 AVI/MP4。
- 设计约束：视频区域最大 460×460；3 帧 PSRAM 最多约 1.27MB（全屏）——当前 PSRAM 余量足够，但不要无限制放大或同时开多路视频。

### 7.7 视频播放关键细节（与 UI 无关部分）

- AVI：仅 MJPEG + PCM/MP3；`iobuf` 128KB；seek 限制 ≤1GB 且带 `idx1`；拖进度会提示。
- MP4：`esp_extractor` + `esp_h264` 软解 + AAC；`EXT_IO_CACHE` 128KB；支持 Constrained Baseline；音频在视频就绪后再启动，起播/seek 同步逻辑在 `video_player.c`。
- 性能：MP4 默认 12fps；转换脚本 `-g fps` 约 1 秒关键帧；每 60 输入帧日志 `MP4 性能:`；`读取/H264/转换` 判断瓶颈。
- 音频：AVI PCM/MP3 和 MP4 AAC 都推入 music_player 的 A2DP 共享环；音乐/视频互斥。A2DP 未连接时没有声音输出、蓝牙状态机会重连；视频画面与音频任务相互独立，但“未连接蓝牙时视频是否继续正常解码/起播等待”需要在设备上实测确认。
- 其他日志：`MP4 音画起播同步`、`seek 请求`、`拖动开始/结束`、`MP4 迟帧`等。
- 已知限制：20fps MP4 复杂场景可能超时/黑屏/重启（历史观察），推荐 12fps 或 MJPEG AVI；AVI >1GB seek 不支持；FLAC seek 从头解码。详见 README。

---

## 8. 音乐播放器 / 音乐页实现要点

（本节的“完整版”细节在 README 音乐章节；这里给接手需要知道的结构与坑）

### 8.1 数据/解码/音频

- `music_player.c`：扫描 `.mp3/.wav/.flac`；解码库 `esp_audio_codec`；输出 44.1kHz 立体声 16-bit PCM；`s_rb` 环形缓冲 256KB PSRAM；`FILE_CHUNK` 64KB；worker 任务栈 10KB **PSRAM**（不做 flash 操作）；命令信号量/队列。
- `music_meta.c`：ID3v2 标题/歌手/专辑/时长/封面；只读 ID3 头声明长度，避免 1MB 限制；LRC 解析（时间戳行/纯文本）。
- `music_cover.c`：硬件 JPEG 解码、缩放（最近邻/双线性）、cover 裁切、box blur；MJPEG/MP4 和背景也复用其硬件 JPEG/缩放能力。
- `music_bt.c`：A2DP source 状态机；SBC 44.1k 立体声；AVRCP CT；SPP 扫描/连接；经典蓝牙；开机自动连接。
- 音频输出无扬声器，只有 A2DP；因此首次连接、对端不存在时的重连日志都正常。
- 歌词动态排版算法：`lyrics_reflow` 根据折行后每行实际高度、候选行/当前行/窗口高度选择能容纳的行集合，当前行居中，当前行纯白其他 60%；超长行保留并裁剪；无时间戳整段换行；歌词区大小随主题变化。
- 空/坏封面：之前已知部分曲目内嵌封面 JPEG 解码失败（非本次引入）；PNG 封面写临时文件 `/sdcard/config/.cover.png`，换歌/离开释放。

### 8.2 音乐页 UI/主题

- 结构/默认布局见 6.4；`music_ui.c` 应用主题（`theme_apply_layout`、`theme_apply_icon_button`、`theme_build_background`、`theme_apply_z_order`、`build_custom_layers`）。
- 顶部返回/菜单/设置固定按钮；不读取主题的按钮位置；主题 topbar opacity 作用于它们。
- 音乐页背景：进入时解码，离开时释放（`music_theme_release_background`）；封面/歌词/自定义层同理；与视频页背景缓存策略不同。
- 底部四侧键：`side_list/side_loop/side_volume/side_output` 可调位置尺寸透明度 Z；图标/动作固定。
- 自定义图层最多 16；动作 11 项；`custom_layer_event_cb` 分发。
- 视口隐藏时只保留状态检测，停止标签/歌词/进度刷新；歌名/歌词/icon 变化才写 LVGL。
- 底部音量键弹出 0–100% 滑块；循环键在列表/单曲/随机间循环；列表键打开播放列表；输出键进入蓝牙选择。
- 手势区：封面/标题/歌词区（y 60–330）双击播放/暂停；不覆盖进度条、底栏、顶栏。
- 音乐菜单/播放列表/设置页为固定样式（与视频页不同，音乐页编辑器的图层只覆盖主页面）。

### 8.3 已知问题/坑（音乐）

- A2DP 重配置/AVRCP：见 5.4/README；不要设置 `pref_mcc`；保持 AVRCP。
- 列表静态数组吃内部 RAM → 改 PSRAM 动态；文件扫描慢 → 用 stat()；ID3 大文件 → 只读 tag 长度。
- 蓝牙初始化/ NVS：`settings_init` 里 `nvs_flash_init`；LVGL 栈必须内部 RAM。
- FLAC seek 从头解码；大文件慢；`FLAC` 与 `WAV/MP3` 的 seek 路径不同。
- 部分封面损坏只是该曲目；不是 UI 回归。
- SD 卡挂载速度：必须优先 20MHz；若退回 400kHz，所有媒体卡顿会被误判为解码/UI 问题。

---

## 9. 内存、任务与缓冲

### 9.1 当前配置

`main/sdkconfig` 实际关键项：

```ini
CONFIG_IDF_TARGET="esp32s31"
CONFIG_ESPTOOLPY_FLASHSIZE="16MB"
CONFIG_SPIRAM=y
CONFIG_SPIRAM_MODE_OCT=y
CONFIG_SPIRAM_SPEED_200M=y
CONFIG_SPIRAM_USE_MALLOC=y
CONFIG_SPIRAM_IGNORE_NOTFOUND=y
CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=0
CONFIG_SPIRAM_MALLOC_RESERVE_INTERNAL=32768
CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY=y
CONFIG_BT_BLUEDROID_TASK_STACK_IN_EXT_MEM is not set
CONFIG_BT_ENABLED=y
CONFIG_BT_CLASSIC_ENABLED=y
CONFIG_BT_SPP_ENABLED=y
CONFIG_BT_A2DP_ENABLE=y
CONFIG_BT_AVRCP_ENABLED=y
CONFIG_BT_BLE_ENABLED=n
CONFIG_FREERTOS_HZ=1000
CONFIG_LV_COLOR_DEPTH=16
CONFIG_LV_MEM_CUSTOM=y
CONFIG_LV_USE_LARGE_COORD=y
CONFIG_LV_FONT_FMT_TXT_LARGE=y
CONFIG_LV_FONT_MONTSERRAT_40=y   # 仍启用但当前未链接（视频符号字体已移除）
CONFIG_ESP_MAIN_TASK_STACK_SIZE=3584
```

- CPU 320MHz；Flash 16MB；实际 flash 参数 `dio`/`80m`；PSRAM 200MHz octal。
- `CONFIG_LV_FONT_MONTSERRAT_40=y` 是历史配置；`lv_font_montserrat_40` 已无引用（上一版去掉视频符号字体后链接不再包含），可考虑关掉以整洁配置；目前不影响运行。
- `sdkconfig.defaults` 同时包含历史 S3 和 S31 段；以实际 `sdkconfig` 为准。

### 9.2 内存布局与当前占用

| 数据 | 位置 | 当前值/说明 |
|---|---|---|
| LVGL 绘制缓冲 | PSRAM | 2 × 84,672 B（92 行/块，约 169KB，1/5 屏）；64B 对齐；`psram_dma_direct` |
| LVGL 对象/字体缓存/`malloc` 默认 | PSRAM | `SPIRAM_MALLOC_ALWAYSINTERNAL=0` |
| 音乐 PCM ring | PSRAM | 256KB（约 1486ms @44.1k 立体声） |
| 音乐 SD 读取块 | PSRAM | 64KB |
| 音乐封面/歌词/列表/解码缓冲 | PSRAM | 动态；离开/换歌时释放 |
| 视频 MP4 读取缓存 | PSRAM | 128KB |
| 视频 AVI 读取缓冲 | PSRAM | 128KB |
| 视频 3 帧缓冲 | PSRAM | 默认 3×312,832 B ≈ 0.9MB；按视频区尺寸动态；首次播放分配，离开/互斥停止释放 |
| 视频背景图 RGB565 | PSRAM | 460×460×2 ≈ 0.4MB；初始化解码并缓存；列表/设置共享 |
| 主题背景 JPEG（music + video） | 堆（约 39,477B/张） | 主题加载时 Base64 解码；音乐页背景显示另解码 0.4MB，离开释放 |
| 文件列表/文本预览/页表/图片解码缓冲 | PSRAM | 动态 |
| 音乐 worker 栈 | PSRAM | 10KB，不做 flash 操作 |
| Wi‑Fi/BT DMA/BT 栈、LVGL 栈、自动连接栈 | 内部 RAM | 不能放 PSRAM |
| LVGL 任务栈 | 内部 RAM | 10KB，优先级 2 |

**最近一次启动实测（最终固件，2026-12-16 18:51）**：

- `settings_init`（蓝牙初始化前）：内部 `237KB`（最大连续块 `160KB`），PSRAM 可用 `15.3MB`。
- 蓝牙初始化后：内部 `188KB`（最大连续块 `124KB`），PSRAM 可用 `14.5MB`。
- 对比：缓冲区实验时期（无 v5 视频主题功能时）蓝牙后约 192KB 内部、PSRAM 14.9MB；当前 v5 主题静态结构/对象/视频背景使内部再少约 4KB、PSRAM 再少约 0.4MB。属当前基线，不是异常。
- 视频帧缓冲/视频预读在启动时尚未分配；播放视频后继续占用；视频背景 0.4MB 常驻（换来进入无解码延迟）。

**“内部 RAM 紧张”的历史教训（务必保留）**

- 内部 RAM 约 500KB；Wi‑Fi + BT + LVGL 同时存在很紧。
- 不要把会碰 flash/NVS 的任务栈放 PSRAM；LVGL 回调里可能初始化蓝牙/NVS/写配置。曾出现 `assert failed: spi_flash_disable_interrupts_caches_and_other_cpu`。
- `CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=0` 不能改回大值；否则小对象/字库缓存/文件列表占满内部 RAM，导致 Wi‑Fi/LWIP 或 BT 初始化失败。
- 增大 PSRAM 缓冲不会提高 H.264 软解/SPI 带宽；内部 RAM 紧张时优先把“大且不碰 flash”的缓冲移 PSRAM，而不是挤内部堆。
- 改内存参数后，至少检查 `settings_init` 和“蓝牙初始化后”两行内部余量 + 一次 Wi‑Fi/BT/音乐/视频实际操作。

### 9.3 缓冲扩容实验（当前生效参数）

| 项 | 原值 | 当前值 | 回退位置 |
|---|---|---|---|
| LVGL 双绘制缓冲 | 1/10 屏（2×约 42KB） | **1/5 屏（2×84,672B，92 行/块）** | `main.c` `LVGL_DRAW_BUF_DIV` 5→10 |
| 音乐 PCM 环形缓冲 | 128KB | **256KB** | `music_player.c` `RB_SIZE` |
| 音乐 SD 读取块 | 32KB | **64KB** | `music_player.c` `FILE_CHUNK` |
| MP4 读取预读缓存 | 64KB | **128KB** | `video_player.c` `EXT_IO_CACHE` |
| AVI 工作读取缓冲 | 64KB | **128KB** | `video_player.c` AVI `iobuf` |

- 启动日志确认：`LVGL 绘制缓冲: 2 x 84672 bytes (92 行/块)`；`音频流缓冲: PCM ring=256KB(~1486ms), SD 读取块=64KB`。
- 设计意图：减少 SD/FATFS 读取次数、减少 LVGL flush 次数、吸收播放抖动。
- 风险/限制：
  - 不能提高 H.264 解码速度、屏幕 SPI 带宽；MP4 若瓶颈在 “H264” 或 “转换”，扩容无感。
  - 音频环从 128KB 增到 256KB，理论上增加暂停/停止/切歌的排队延迟；如果按键延迟变明显，优先回退音频环/读取块。
  - 视频预读缓冲省的是 SD 读；如果 `MP4 性能` 的“读取”本来就很小，收益有限。
  - 实际主观收益尚未实测；不要只凭 log 断言更流畅。
- 视频帧缓冲不在本次扩容范围：按视频尺寸动态分配；默认 460×340×3 约 0.9MB，离开视频页释放。
- 回退后仍需重新构建/烧录；如果同时回退所有项，PSRAM 可回到约 14.9MB（蓝牙后）基线。

### 9.4 64MB PSRAM 评估（历史结论）

- 已分析过换 64MB PSRAM 的可行性：PSRAM 驱动的密度枚举（如 0x6 → 64MB）和 S31 地址映射范围可覆盖 64MB；但这是**软件/驱动层分析**，没有实际换芯片/板级验证。
- 当前 16MB PSRAM 可用约 14.5MB，常驻大头是 LVGL 对象/绘制缓冲、音频环、视频背景/帧缓冲；短期瓶颈更多是软件 H.264 解码、SPI 屏幕带宽、CPU 与 SD 访问，而不是 PSRAM 容量。
- 因此当前选择是：先在 PSRAM 侧适度扩缓冲（见 9.3），不动硬件；在实测证明内存不足前不换 64MB 芯片。若未来需要换，需重新验证 PSRAM 时序、初始化、分区/SDK 配置、功耗和板子兼容性。

### 9.5 运行期清理与刷新优化

- 隐藏页面不再刷新：音乐页隐藏后只保留后台播放状态检测；视频页控制/帧轮询定时器暂停；后台切歌不再解码大封面。
- 音乐背景按需解码、离开释放；封面、PNG 临时文件、歌词等释放；视频背景初始化后常驻缓存（0.4MB，三页共享）。
- 视频页空闲不轮询帧；蓝牙状态约每秒更新而不是 30ms；视频帧缓冲离开/互斥停止时释放。
- 文件管理器预览关闭/离开时释放 JPEG/文本/页表/canvas 缓冲；桌面隐藏时状态栏定时器不刷新。
- 音乐页对象内容去重写（时间/总时长/蓝牙/播放图标、歌词行只在变化时写）减少重绘。
- 代价：音乐页重新进入需重新解码背景/封面（约 0.4MB 级 PSRAM）。

---

## 10. 测试体系与验证方法

### 10.1 编辑器自动化（PC）

- 脚本：`E:/项目/.tmp_video_editor_test.mjs`（121,455 B）；命令 `node E:/项目/.tmp_video_editor_test.mjs`。
- 运行环境：Node v26 + Edge headless + CDP 9333；脚本管理浏览器生命周期、临时用户目录、截图。
- 最近结果：**277 passed / 0 failed**；日志 `E:/项目/.tmp_video_editor_test_run.log`。
- 覆盖范围见 3.4；包含真实鼠标拖动/缩放的 CDP 事件，不只是静态检查。
- 注意：脚本运行时重写 `.tmp_video_default_theme.json`、`video_page_editor_full.png`、`.tmp_video_editor_custom_action.png`。如果改了编辑器默认布局，这三个产物会变；记得重新同步 `main/theme.json`（如果默认布局要进内嵌主题）并重建固件。
- 旧测试 artifacts：`.tmp_home_editor_test.mjs`、`.tmp_home_limits_test.mjs`、`.tmp_home_final_smoke.mjs`、`.tmp_custom_editor_test.mjs`、`.tmp_custom_cap_test.mjs`；它们对应历史编辑器功能，不保证覆盖 v5 最新结构。

### 10.2 固件验证记录（按时间倒序）

| 日期/时间 | 内容 | 结果/日志 |
|---|---|---|
| 2026-12-16 18:51 | 最终固件烧录 + 启动（SD 旧 v3 主题，旧 video 被忽略） | 无 panic；视频默认布局 64/12；背景 music fallback；PSRAM 14.5MB/内部 188KB；`E:/项目/.tmp_video_theme_final_boot.log` |
| 2026-12-16 18:36 | v5 测试主题（内嵌、2 自定义层、视频区 440×330）启动 | v5 解析、2 custom、`视频显示区 440x330`、video theme 背景；无 panic；`.tmp_video_theme_test_boot.log` |
| 2026-12-16 18:14 | 视频页二次元风格初版启动 | 背景加载、10 个视频、PSRAM 14.5MB、内部 192/128；无 panic；`.tmp_video_style_boot.log` |
| 2026-12-16 17:33 | PSRAM 缓冲扩容实验启动 | 2×84,672B、ring 256KB、PSRAM 15.3/14.9MB、内部 241/192KB；无 panic；`.tmp_buffer_exp_boot.log` |
| 2026-12-16 17:05 | 首页 v1 固件启动 | home 2×8、默认主题/背景；无 panic；`.tmp_home_boot.log` |
| 2026-12-16 ~12:31 | 音乐自定义图层固件启动 | 无 panic；`.tmp_custom_layers_boot.log` |
| 2026-12-16 ~12:06 | 歌词自动换行固件启动 | 无 panic；`.tmp_lyric_wrap_boot.log` |
| 2026-12-16 ~11:58 | 音乐底栏侧键固件启动 | 无 panic；`.tmp_side_buttons_boot.log` |
| 2026-12-16 ~11:26 | 音乐页二次元风格固件启动 | 无 panic；`.tmp_music_ui_boot_final.log` |
| 2026-12-16 10:34 | GSP 迁移回滚到 LVGL 8 后的启动 | `.tmp_rollback_boot.log`（历史） |
| 更早（12/13–12/15） | 文件管理器、设置、预览、音乐、视频、编码等开发 | 见 README 与日志；早于本次 v5 |

- 以上都是“启动/日志级”验证；UI 像素/触控/长时间播放仍需人工。
- 历史日志在 `E:/项目/.tmp_*`，其中也有 GSP 时代/中间失败尝试；只以本表/README 中标注成功的为准。
- 最终固件 ELF 哈希与 18:51 启动日志一致，确认跑的是最终构建。

### 10.3 手动测试清单（接手后建议按顺序）

1. **SD 主题切换**：
   - [ ] 将 `video_theme_v5_default.json` 或编辑器导出 v5 拷到 `/sdcard/theme.json`，重启；日志应为 `Parsing theme JSON v5`、`Video layout loaded: 13 elements,...`、`Video layout: theme`。
   - [ ] 如果主题解析失败，检查日志 `theme:` 与 JSON；临时移除 SD 主题可回退内嵌 v5。
2. **视频页默认**：
   - [ ] 进入视频页：看到新默认布局（顶栏玻璃面板/标题/3 图标、圆角视频区、底部玻璃面板/细进度条/时间/上拉条、中央三键）。
   - [ ] 顶栏返回/列表/设置图标可点；标题显示文件名；蓝牙状态在视频设置页。
   - [ ] 单击画面约 0.3s 出现三键、3s 自动隐藏；双击暂停/播放。
   - [ ] 播放 AVI 与 MP4；拖动进度；上拉菜单适应/铺满/循环/分辨率；列表选择切换。
   - [ ] 列表/设置/错误弹窗背景与样式正常。
3. **v5 自由布局**：
   - [ ] 在编辑器移动顶栏/标题/图标/视频区/底栏/时间/进度条/上拉条；导出 v5 覆盖 SD；重启确认布局变化。
   - [ ] 改 v5 视频背景图片/纯色、顶栏/底栏透明度、图标色/文字色、圆角；确认固件生效。
   - [ ] 添加视频自定义图层并绑定 `video_fit`、`video_list`、`video_menu`、`video_settings`、`loop_cycle`、`prev/play_pause/next`、`volume`、`bluetooth`；确认点击动作与 Z/遮挡。
   - [ ] 改视频区大小（如 440×330）→ 开机日志 `视频显示区: 440x330`；播放 AVI/MP4 验证画面适配/帧缓冲/seek。
   - [ ] 移动 `tap`/`video` 造成重叠，确认编辑器提示与固件点击行为。
4. **回归**：
   - [ ] 首页滑动、磁贴动作；音乐页播放/歌词/封面/底栏；蓝牙重连；Wi‑Fi；文件管理器预览；MP4 性能日志。
   - [ ] 视频/音乐互斥，离开视频再回来，PSRAM/内部堆余量、温度/长时间稳定性。
5. **Buffer 实验**：
   - [ ] 与回退版本对比音乐按键/暂停/切歌延迟、AVI/MP4 流畅度、UI 滑动；记录 `MP4 性能:`。
   - [ ] 若效果不佳/延迟变差，按 9.3 回退并重测。

### 10.4 测试/验证的已知盲区

- 没有固件自动化测试框架；无法对真实触摸、屏幕像素、音频输出做自动断言。
- 编辑器测试用 CSS/HTML 预览，和真实 LVGL 渲染存在已知近似（见 3.4/11.3）；不覆盖固件应用逻辑。
- v5 测试主题启动验证了创建/排序/背景/动态尺寸设置，但未在测试主题下实际播放。
- 没有设备屏幕截图；唯一截图是编辑器在 PC 上的预览。
- 测试主题/默认主题最后一次强制内嵌验证的差异：内嵌测试主题含 2 个自定义层、视频区 440×330；最终内嵌默认主题为 13 元素/0 自定义/460×340，已由编辑器测试和哈希比对覆盖，但未单独强制启动一次。

---

## 11. 已知问题、限制与风险

### 11.1 固件 / 媒体

- **MP4**：只支持 H.264 Constrained Baseline；软件解码；默认 460 宽 12fps；复杂场景 20fps 可能超时/丢帧，历史观察到黑屏/重启；优先 AVI 或降低分辨率/帧率；看 `MP4 性能:`。
- **AVI seek**：仅 ≤1GB 且带 idx1；超过会提示。
- **FLAC seek**：从头解码跳过，大文件慢；MP3/WAV 偏移 seek 快。
- **蓝牙 A2DP**：无扬声器，必须连蓝牙；首次连接偶发失败自动重连；对端同时反连时“连接中”短暂停留；未连接时反复 A2DP 重连日志正常。
- **A2DP/AVRCP**：保持 AVRCP、SPP、A2DP 配置；不要改回“关 AVRCP”。
- **文件管理**：无中文键盘输入（ASCII 新名/重命名；已有中文名可显示/删除/移动）；非空目录不能直接删；TF 卡未插入时预览/播放不可用；条目上限 1000。
- **预览**：JPEG 8MB/输出 8MB 限制、硬件 JPEG 基线/8 倍数/MCU/128 对齐限制；大 PNG/超大图受 PSRAM；部分损坏封面/图片可能解码失败，属文件问题。
- **SD 速度**：`mount_sd()` 必须优先 `SDMMC_FREQ_DEFAULT`（20MHz）；若退到 400kHz，体感问题会被误判为媒体/UI 问题；看 `TF 卡挂载成功 @20000 kHz`。
- **视频/音乐互斥**：开始视频会停止音乐并释放帧缓冲；开始音乐停止视频；切换瞬间可能短暂延迟。
- **内存**：当前内部堆余量 188KB（最大块 124KB）；任何新增内部 RAM 常驻/栈/大缓冲都会压缩余量；内部 RAM 用尽是历史崩溃高发区。
- **主题**：缺失/非法主题会回退内嵌；旧 v3/v4 `pages.video` 会被忽略（这是特性，不是 bug）；不认识的字段/图层被忽略；视频页 `buttonIcons/buttonActions` 不应用；列表/设置/菜单/错误弹窗不主题化；视频页不解析视频渐变/图案/非背景图片填充。
- **字体/显示**：24px 中文 1bpp；特殊符号/emoji 不走中文字库；键盘符号字体单独；`cjk_font_32` 未引用；`cjk_font_18/20` 未构建。
- **屏幕/触摸**：QSPI 大 canvas 不可靠；触摸失败可无触摸启动；X_GAP=10 / Y_GAP=0 必须保留。
- **仓库**：无版本控制；临时测试/日志不在工程内；容易误改/误删；建议尽快建立 Git 和备份。

### 11.2 主题/编辑器未实现

- 视频列表/设置/上拉菜单/错误弹窗的主题化。
- 视频中央三键自定义图标/动作覆盖（`buttonIcons/buttonActions` 仅保留）。
- 音乐中央三键自定义图标/动作覆盖（同样未实现）。
- 音乐底栏四侧键图标/动作自定义（只能调位置/尺寸/透明度/Z）。
- 视频 `background` 位置/尺寸拖动（编辑器锁定）；`tap` 拖动；视频按钮圆角/边框/阴影；自定义层文字/图片/图标/渐变/图案。
- 视频列表/设置使用独立背景（目前跟随主视频背景/底色，不能单独设置）。
- 首页状态栏/页指示点/背景图/图标/字体大小自定义。
- 视频 `fill` 仅支持 default/solid（背景支持 image）；视频非背景图片/渐变/图案不支持。
- 高斯模糊：只有音乐封面/背景和视频背景生效；其他元素无效果（编辑器隐藏/归零）。

### 11.3 编辑器预览 vs 固件的已知近似

- 进度条预览为白色胶囊，固件是轨道 30%/指示 90%/圆钮；上拉条预览胶囊颜色/透明度为近似（固件 40% 白或主题纯色）。
- 圆形元素（视频区/底部面板/图标按钮）右下缩放手柄可能被圆角裁切；可通过数值输入改 W/H。
- 图标按钮图标色预览用 CSS mask，实际固件用 `img_recolor`；颜色接近但不一定逐像素一致。
- 文本字体/实际换行/中文行高与浏览器预览不同；真实布局以 LVGL 为准。
- 视频画面内容在编辑器里是占位层，不显示真实播放帧。
- 背景图片在编辑器内按 cover 裁切；固件按背景元素 w/h 双线性填充裁切；如果修改背景元素尺寸（编辑器锁定）会出现差异。
- 预览中的“按钮动作/图标”字段不反映固件固定行为（固件不应用）。

### 11.4 文档/配置债务

- `README.md` “烧录”节使用旧工程路径/旧速度；`相关工程` 把 `E:/esp_src/s31_filemgr` 称为本工程；当前是 `E:/esp_src/s31_filemgr_gsp`。以本交接文档为准，后续可修 README。
- `README` 内部 RAM 早期“201KB→270KB”是旧基线；当前实测以 9.2 为准。
- `sdkconfig.defaults` 顶部历史 S3 配置与 S31 段混用；不要盲目从 defaults 重建配置。
- `theme/` 目录的旧 `theme.json`/`background.jpg` 不是当前运行时主题；当前是 `main/theme.json` 和背景 Base64。
- `CONFIG_LV_FONT_MONTSERRAT_40=y` 仍启用但当前未链接；可清理。
- `main/cjk_font_18.c`、`cjk_font_20.c` 未构建；如确认无用可移除。
- 所有测试脚本在 `E:/项目/.tmp_*`，不在工程内，不受版本控制；交接后建议整合。
- 项目目录名带 `gsp`，历史误导；不要因此恢复 GSP 架构。

### 11.5 高风险操作（不要做）

- 不要把 LVGL 栈、自动连接任务栈、Bluedroid 栈、执行 NVS/flash 的任务栈改到 PSRAM。
- 不要把 `CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL` 改回非 0；不要盲目扩大内部保留区。
- 不要在固件中直接让新外设缓冲从 PSRAM DMA，除非确认外设和驱动支持（当前只有显示 SPIIO 明确启用 `psram_dma_direct`）。
- 不要把视频/音乐/文件任务的 flash 访问与大图解码/长操作放在同一任务栈/无锁路径。
- 不要同时启动两个 `idf.py flash`/monitor；烧录前释放 COM3。
- 不要在未备份的情况下覆盖 `main/theme.json`、当前 SD 主题、或做大规模清理。
- 不要引用旧 `theme/theme.json` 或旧 GSP 场景文件作为当前主题。
- 不要让视频区/帧缓冲超过显示范围或 PSRAM 预算；不要同时多路视频/音乐解码。
- 不要在 SD 主题仍为 v3 时误以为编辑器视频布局已生效。

---

## 12. 回滚与恢复手册

### 12.1 缓冲回滚

| 项目 | 当前 | 回退 | 文件 |
|---|---:|---:|---|
| LVGL 绘制缓冲除数 | 5（1/5 屏） | 10（1/10 屏） | `main/main.c` `LVGL_DRAW_BUF_DIV` |
| 音乐 PCM ring | 256KB | 128KB | `main/music_player.c` `RB_SIZE` |
| 音乐读取块 | 64KB | 32KB | `main/music_player.c` `FILE_CHUNK` |
| MP4 预读 | 128KB | 64KB | `main/video_player.c` `EXT_IO_CACHE` |
| AVI 读取 | 128KB | 64KB | `main/video_player.c` AVI `iobuf` |

- 回滚后重新 build + flash；启动日志应显示旧缓冲值；内部 RAM 不变（都在 PSRAM）。
- 若只需回滚音频环/读取块，可保留 1/5 绘制缓冲和视频预读；先小步对比，避免一次改太多无法归因。

### 12.2 主题回滚

- 当前默认 v5：`E:/项目/video_theme_v5_default.json`（与 `main/theme.json` 相同）。
- 旧 v4 备份：`E:/项目/.tmp_main_theme_v4_backup.json`。
- SD 主题：若新主题导致异常，将 `/sdcard/theme.json` 删除/改名后重启，固件会回退：
  - 有 `/sdcard/theme/theme.json` 则用；否则用内嵌 `main/theme.json`（v5）。
- v5 视频布局异常/想临时退出视频页主题：
  - 最简单：把 `pages.video` 从 SD theme 移除，或把 `version` 设为 <5（旧视频节也会被忽略）；固件使用默认视频布局 + 音乐背景回退。注意编辑器导出的 v5 主题里 version 为 5。
  - 若想回到旧视频 UI（7 元素 84px）——**当前固件已不再支持旧视频主题**；只能回退固件版本/旧源码。
- 编辑器默认布局还原：编辑器「恢复本页默认」/「全部恢复」；或重新载入当前默认 v5 JSON。
- 内嵌主题改了之后出现异常：恢复 `main/theme.json` 备份（`.tmp_main_theme_v4_backup.json` 是 v4；当前默认 v5 副本是 `video_theme_v5_default.json`），重新构建/烧录。

### 12.3 固件/工程回滚

- `E:/esp_src/s31_filemgr_gsp_archive_20261216_1026`：GSP 迁移尝试归档；不是当前功能版本，不要直接用于回退 v5 功能。
- `E:/esp_src/s31_filemgr`：更早稳定参考，缺少近期音乐/首页/视频 v5 功能；仅作参考。
- 没有保存每轮固件二进制快照；回退到历史功能版本需要从源码/备份/历史日志重建。当前 `build/` 会被下一次构建覆盖；若需要保留当前固件，请先复制 `build/esp32s3-idf5_co5300-qspi_lvgl8.bin`。
- 无 Git：建议立即做：
  ```powershell
  cd E:/esp_src/s31_filemgr_gsp
  git init
  # .gitignore 参考：build/、managed_components/、sdkconfig（视团队策略）
  git add .
  git commit -m "baseline: LVGL8 S31 player with video theme v5"
  ```
  （注意：`managed_components/` 是否入库依团队习惯；`sdkconfig` 如果入库便于复现构建。）
- 恢复构建：
  ```powershell
  . "C:/Espressif/idf61_env.ps1"
  Set-Location "E:/esp_src/s31_filemgr_gsp"
  idf.py -B build -DIDF_TARGET=esp32s31 build
  idf.py -B build -p COM3 flash
  ```

### 12.4 恢复检查点

- 启动日志无 panic/assert。
- `ELF file SHA256` 与本地 ELF 匹配。
- `Theme loaded` / `Video layout` 符合预期（theme vs default、custom 数量）。
- 蓝牙初始化后内部/PSRAM 余量符合 9.2。
- 首页/音乐页/视频页创建日志、无异常。
- 关键 UI 手动检查。

---

## 13. 决策记录与工作历史

### 13.1 关键决策

| 主题 | 决定 | 原因/影响 |
|---|---|---|
| 架构 | 保持 **LVGL 8.4**，不迁移 GSP/Studio | GSP 迁移尝试后否决并回滚；GSP 归档保留。后续不要在未获明确要求时重启迁移 |
| 主题格式 | v5；视频页仅在 `version >= 5` 解析 | 保护旧主题；v3/v4 旧视频节从未应用，直接忽略；v5 新元素缺失可补默认 |
| 视频页自由编辑 | 13 个固定元素全部独立；顶栏玻璃面板与标题/图标分离，底栏面板与进度条/时间/上拉条分离 | 用户选择“极致版”；最大自由度；交互区 `tap` 仍只能改数值，避免误拖 |
| 视频中央三键 | 保持固定图标/固定动作；自定义动作通过 **自定义图层** 实现 | 控制复杂度，避免语义混乱；buttonIcons/Actions 仅保留 JSON |
| 视频二级页 | 列表/设置/菜单/错误弹窗保持固定，跟随视频背景/底色 | 控范围/风险；主播放页已完整可编辑 |
| 视频填充限制 | 背景 default/solid/image；其他元素 default/solid；编辑器不提供不支持的渐变/图案/非背景图片 | 避免“编辑器能调、固件不生效” |
| 模糊 | 只音乐封面/背景、视频背景；视频非背景元素隐藏/归零 | LVGL 8.4 无原生高斯模糊；避免误导 |
| 视频背景缓存 | 初始化时解码并常驻（0.4MB），列表/设置共享；旧主题回退音乐背景 | 换进入无解码延迟；内存仍充足 |
| 音乐背景缓存 | 进入音乐页时解码，离开释放 | 与视频策略不同；降低后台常驻 |
| 视频区尺寸 | 动态 `video_player_set_view_size()`，帧缓冲按需/扩容 | 让视频区真正可编辑；需要实机验证播放 |
| 内存 | 尽量 PSRAM，内部 RAM 保护；默认 malloc 走 PSRAM；flash/NVS 任务栈必须内部 | 历史崩溃教训；底线 |
| 缓冲扩容 | 先只调 5 项 PSRAM 缓冲，内部 RAM 不变；保留回滚常量 | 用户要求“先这么做试试”；效果待实测 |
| 64MB PSRAM | 暂不换硬件；驱动/地址分析可行但未板级验证；先做软件优化 | 当前 PSRAM 14.5MB 可用；瓶颈不在容量 |
| 首页 | Tileview 横向页面 + 可编辑页面/磁贴；状态栏/页指示点固定；最多 6/32 | 用户选择完整版；当前 SD 无 home 时默认 2×2 |
| 测试 | 编辑器无头 Edge 277 项；固件以启动日志+人工为主 | 无硬件自动化框架；需人工补足触控/视觉/音视频验证 |
| 测试主题 | 临时强制内嵌验证 v5 解析；最终不保留开关 | 验证后恢复；SD 仍优先 |

### 13.2 工作历史时间线（根据日志/文件时间，近似）

| 时间 | 工作 | 证据/产物 |
|---|---|---|
| 2026-12-13 ~ 12-14 | 文件管理器基础、显示/触摸、中文字库、预览、设置/Wi‑Fi/BT 等基础功能 | README、main 源文件、早期日志 |
| 2026-12-15 | 无线音乐播放器、蓝牙 A2DP、封面/歌词、视频播放器（AVI/MP4）、视频转换、音乐页二次元风格/图标 | `build_serial.log`、`.tmp_build_restyle*`、`.tmp_music_ui_boot_final.log`、`music_ui_layout_preview.png` |
| 2026-12-16 早段 | GSP/Studio 迁移尝试、诊断、截图；10:26 归档并回滚到 LVGL 8 | `.tmp_gsp_*`、`.tmp_rollback_*`、archive 目录 |
| 2026-12-16 11:00–11:58 | 音乐页图标/底栏侧键、二次元风格最终固件 | `.tmp_music_ui_*`、`.tmp_side_buttons_*`、`layout_editor_side_buttons.png` |
| 2026-12-16 12:00–12:07 | 歌词自动换行 | `.tmp_lyric_wrap_*` |
| 2026-12-16 12:20–12:33 | 音乐页自定义图层（编辑器 + 固件） | `.tmp_custom_*`、`custom_layer_editor_*.png` |
| 2026-12-16 16:45–17:06 | 首页横向分页/可编辑页面磁贴（编辑器 + 固件 + 启动验证） | `.tmp_home_*`、`home_page_editor_*.png` |
| 2026-12-16 17:15–17:34 | PSRAM 缓冲扩容实验（1/5 绘制缓冲、音频环、读取块、视频预读） | `.tmp_buffer_exp_*`、README 缓冲章节 |
| 2026-12-16 18:00–18:14 | 视频页二次元风格初版（背景、图标、玻璃面板、错误卡片等） | `.tmp_video_style_*` |
| 2026-12-16 18:24–18:38 | 视频页 v5 主题/编辑器“极致版”设计、实现、测试（最终回归 277 项） | `.tmp_video_theme_v5_spec.md`、`layout_editor.html`、`.tmp_video_default_theme.json` |
| 2026-12-16 18:36 | 内嵌 v5 测试主题启动验证（动态视频区 440×330、2 自定义层） | `.tmp_video_theme_test_boot.log` |
| 2026-12-16 18:45–18:52 | 最终 v5 固件构建/烧录/启动；旧 v3 主题 video 节忽略修复；编辑器 277 项复跑 | `.tmp_video_theme_final_*`、`.tmp_video_editor_test_run.log` |
| 2026-12-16 18:53 | README 同步 v5 文档 | `README.md` |
| 2026-12-16 20:58 | 本交接文档 | `HANDOVER.md` |

> 说明：上表部分早期工作时间为文件时间/日志近似；以日志内容为准。早于 12/16 的细节见 README 与旧日志。

### 13.3 已否决/避免的方案

- **ESP-GSP Studio 迁移**：否决；当前保留 LVGL 8 工程；archive 只作历史。
- **换 64MB PSRAM 以解决卡顿**：未采纳为当前方案；容量不是首要瓶颈，硬件未验证。
- **继续盲目扩大所有缓冲**：当前只做了 5 项 PSRAM 扩容；其余等实测。
- **旧视频主题兼容（7 元素/84px）**：旧版从未被固件应用，直接忽略，不迁移；避免 v3/v4 旧视频页混入 v5。
- **视频三键自定义动作/图标**：暂不实现；通过自定义图层提供视频动作。
- **视频二级页面主题化**：暂不实现；保持固定样式。

---

## 14. 下一步建议（按优先级）

### P0（接手先做）

1. 建立 Git 基线/备份当前工程、`main/theme.json`、当前固件 bin、SD 主题。
2. 把 v5 默认主题或编辑器导出的 v5 主题拷到 SD，按 10.3 完成视频页人工验收；重点记录问题（位置重叠/触控/图像/蓝牙/性能）。
3. 跑一次完整回归：首页、音乐（播放/歌词/封面/切歌/暂停/seek）、视频 AVI/MP4、文件预览、Wi‑Fi/BT；抓启动日志 + 观察内部/PSRAM 余量。
4. 检查 v5 自定义图层动作在固件真实点击（截图/记录）。

### P1（近期）

5. 实测 buffer 扩容的收益与延迟；若音频延迟明显，先回退音频环/读取块，再对比。记录 `MP4 性能:`。
6. 决定是否继续完善视频编辑器：列表/设置/菜单/错误弹窗主题化；中央三键图标/动作；视频背景渐变/图案；视频按钮圆角/边框；grabber/slider 更精确预览；手柄被圆角裁切问题。
7. 将编辑器测试脚本、默认主题导出、截图移入工程 `tools/tests/` 或在 README 写明外部路径；补 `npm`/Node 依赖说明。
8. 修 README 过时的烧录/路径/内存基线；合并重复说明。
9. 清理构建负债：`CONFIG_LV_FONT_MONTSERRAT_40`、`cjk_font_18/20`、旧 `theme/`；确认不影响任何功能。

### P2（可选）

10. 固件增加可重复的“强制内嵌主题”测试模式/构建开关（避免临时改 `theme.c`）。
11. 改进视频区动态尺寸的运行时测试/日志；对极端尺寸做限制与提示（如最小/最大、超内存处理）。
12. 视频/音乐按钮图标和动作可配置化（如产品需要）。
13. 如确认需要更大 PSRAM，再评估 64MB 换芯、时序、功耗、驱动与地址映射验证。
14. 设备端截图/调试抓图机制（目前只能看日志/PC 编辑器截图）。
15. 代码模块化：`video_ui.c` 约 60KB+，编辑器 HTML 约 200KB；后续可拆分/注释补强。

---

## 15. 附录

### 15.1 当前最终验证命令速查

```powershell
# 构建
. "C:/Espressif/idf61_env.ps1"
Set-Location "E:/esp_src/s31_filemgr_gsp"
idf.py -B build -DIDF_TARGET=esp32s31 build

# 烧录（约 5 分钟）
idf.py -B build -p COM3 flash

# 核对哈希
Get-FileHash build/esp32s3-idf5_co5300-qspi_lvgl8.bin -Algorithm SHA256
Get-FileHash build/esp32s3-idf5_co5300-qspi_lvgl8.elf -Algorithm SHA256

# 编辑器回归（PC）
Set-Location "E:/项目"
node .tmp_video_editor_test.mjs

# 查看最终启动日志关键行
Select-String -Path "E:/项目/.tmp_video_theme_final_boot.log" -Pattern 'ELF file SHA256|Theme loaded|Video layout|视频主题已应用|视频背景|视频界面已创建|settings_init|蓝牙初始化后|panic|assert'
```

### 15.2 关键常量/默认值

| 项 | 值 |
|---|---|
| 屏幕/画布 | 460×460；X_GAP=10，Y_GAP=0 |
| 默认视频区 | 460×340；圆角 18 |
| 视频默认按钮 | 64px / 间距 12；controls 216×64 at 122,198 |
| 视频默认 tap | 0,40,460×340；z 40 |
| 视频默认 controls z | 50；自定义动作层需 > tap.z |
| 音乐默认三键 | 56px / 间距 8；controls 138,394,184×56 |
| 音乐默认底栏侧键 | 34/86/330/384，y=400，44×44，z=131..134 |
| 默认背景透明度 | 音乐/视频均为 55（视频背景为独立图） |
| 首页 | 2 页 × 4 磁贴默认；最多 6 页/32 磁贴；每页 2×2 |
| 自定义层上限 | 音乐 16 / 视频 16；形状 rect/rounded/circle/line |
| 视频元素数 | 13 固定 + 最多 16 自定义 |
| 领域版本 | 主题 v5；旧视频节仅 v3/v4 忽略 |
| 视频帧缓冲 | 3 块，默认每块 312,832 B；动态按 w×h×2 对齐 128 |
| 音频环 | 256KB PSRAM；约 1.49s @44.1k 立体声 |
| 绘制缓冲 | 2×84,672 B（92 行/块） |
| 应用分区 | 8MB @0x10000；当前镜像 4,995,648 B，约 40.5% 空闲 |
| 屏幕亮度 | 默认 80%；0–100 可调 |
| 音量 | 0–100，默认 100；音乐/视频共用 |
| 视频上限默认 | 480P；可选 240/360/480/720 |
| 视频模式默认 | 等比适应（`video_fit=0`） |
| 视频循环默认 | 关（`video_loop=0`） |
| 音乐循环默认 | 列表循环（`music_loop=0`） |

### 15.3 主题动作 ID 与元素名速查

- 音乐固定元素：background, topbar, cover, title, artist, album, lyrics, tap, slider, pos, dur, grabber, controls, side_list, side_loop, side_volume, side_output（17）。
- 视频固定元素：background, topbar, title, back, list, settings, video, bottom, slider, grabber, pos, tap, controls（13）。
- 首页：home_tile + pageCount。
- 音乐动作：none, home, music_list, music_menu, music_settings, loop_cycle, volume, bluetooth, prev, play_pause, next（11）。
- 视频动作：none, home, video_list, video_menu, video_settings, prev, play_pause, next, loop_cycle, video_fit, video_res, volume, bluetooth（13）。
- 首页动作：none, filemgr, music, video, settings, wifi, bluetooth, rescan, about（9）。

### 15.4 重要日志关键字

| 关键字 | 含义 |
|---|---|
| `ELF file SHA256` | 当前运行 ELF；与构建 ELF 哈希比对 |
| `Parsing theme JSON vN` | 主题版本 |
| `Theme loaded from` | 主题来源（SD/embedded） |
| `Video layout loaded` / `Video layout: theme` | v5 视频主题生效 |
| `Ignoring legacy pages.video` | 旧 v3/v4 视频节被忽略，使用默认 |
| `Video layout: default` / `视频主题已应用: default` | 视频默认布局 |
| `视频显示区: WxH` | 动态视频区尺寸/帧上限 |
| `视频背景图已加载` / `视频背景使用颜色` | 视频背景/纯色回退 |
| `settings_init` / `蓝牙初始化后` | 内部/PSRAM 余量 |
| `LVGL 绘制缓冲` / `音频流缓冲` | 缓冲实验参数 |
| `TF 卡挂载成功 @20000 kHz` | SD 速度 |
| `MP4 性能:` / `MP4 音画起播同步` | MP4 性能与同步 |
| `A2DP ...` / `BTA_AV_OPEN_EVT::FAILED` | 蓝牙连接状态（无目标时正常） |
| `Guru Meditation` / `assert failed` / `Backtrace:` | 崩溃 |

### 15.5 验证物与截图

| 文件 | 说明 |
|---|---|
| `E:/项目/.tmp_video_theme_final_boot.log` | 最终固件启动验证（SD v3 回退） |
| `E:/项目/.tmp_video_theme_final_flash.log` | 最终烧录日志（Hash verified） |
| `E:/项目/.tmp_video_theme_test_boot.log` | v5 测试主题启动验证 |
| `E:/项目/.tmp_video_test_theme.json` | v5 测试主题（2 自定义层/440×330） |
| `E:/项目/.tmp_video_editor_test_run.log` | 编辑器 277 项测试结果 |
| `E:/项目/.tmp_video_editor_test.mjs` | 编辑器全量回归脚本 |
| `E:/项目/video_page_editor_full.png` | 视频页编辑器主截图 |
| `E:/项目/.tmp_video_editor_custom_action.png` | 视频自定义图层动作属性截图 |
| `E:/项目/video_theme_v5_default.json` | 可直拷 SD 的默认 v5 主题 |
| `E:/项目/.tmp_main_theme_v4_backup.json` | 旧 v4 主题备份 |
| `E:/项目/.tmp_video_theme_v5_spec.md` | v5 主题/编辑器规格（实现依据） |
| `E:/项目/.tmp_video_theme_final_build.log` | 最终构建日志（无 warning） |
| `E:/项目/.tmp_video_theme_final_boot.err` | monitor stderr（通常无内容） |

### 15.6 相关工程 / 归档

| 路径 | 说明 |
|---|---|
| `E:/esp_src/s31_filemgr_gsp` | 当前工程 |
| `E:/esp_src/s31_filemgr` | 早期稳定参考（不完整：无近期功能） |
| `E:/esp_src/s31_filemgr_gsp_archive_20261216_1026` | GSP 尝试归档（否决） |
| `E:/esp_src/s31_lvgl8_demo` | 官方 LVGL8 点亮示例 |
| `E:/esp_src/s31_voice` | 本地语音识别（无关） |
| `E:/esp_src/s31_bt_music` | 蓝牙音乐播放器参考 |
| `E:/esp_src/s31_sensor_web` | 传感器网页 + TF 管理 + NAND 测试 |

### 15.7 术语

- **PSRAM**：外部伪静态 RAM，本板 16MB；大对象/缓冲主要放这里。
- **内部 RAM**：约 500KB，供 DMA/栈/系统/蓝牙/Wi‑Fi/LVGL 任务栈等；紧张。
- **A2DP**：蓝牙高级音频分发协议；本板唯一音频输出。
- **AVI/MP4**：视频容器；AVI 使用 MJPEG，MP4 使用 H.264 Baseline。
- **HDMI?** 无；仅 AMOLED。
- **Tileview**：LVGL 横向分页容器，首页用。
- **主题/主题 JSON**：`theme.json`（v5）；SD 优先，内嵌兜底。
- **编辑器**：`tools/layout_editor.html`，PC 浏览器离线使用；改完导出 JSON 拷到 SD。
- **Tap**：视频页手势有效区图层，只影响点击/双击，不可见、不可拖动（只能改数值）。
- **Z**：图层层级；越大越靠上；动作层需要高于 tap。
- **V5**：当前主题格式版本；视频页新 schema 仅 v5 解析。

---

### 交接确认（接手人可勾选）

- [ ] 已阅读 README + 本交接文档，明确不要恢复到 GSP 架构。
- [ ] 已确认 COM3、板子、TF 卡、当前固件/主题状态。
- [ ] 已备份当前工程/主题/固件，并建议建立 Git 基线。
- [ ] 已跑 `node E:/项目/.tmp_video_editor_test.mjs`（277/277）。
- [ ] 已将 v5 主题放到 `/sdcard/theme.json` 并实机验证视频页。
- [ ] 已人工回归音乐、视频、首页、文件管理器、Wi‑Fi/BT。
- [ ] 已实测/评估缓冲扩容收益；记录回退需求。
- [ ] 已确认未实现项和优先级（视频二级页主题化、三键图标/动作等）。
- [ ] 已更新 README 的过时烧录/路径/内存说明（或明确交由后续处理）。
- [ ] 已清理或归档 `E:/项目/.tmp_*` 测试/日志，并把必要测试纳入工程。

---

**文档结束。**  
维护建议：每次改变固件哈希、默认主题、测试结果或验证状态时，在本文件顶部“当前交付状态”和“最后验证”记录更新；保持 `main/theme.json` 与编辑器默认导出同步；任何视频页 v5 相关修改都要同时跑编辑器回归与至少一次启动日志验证。
