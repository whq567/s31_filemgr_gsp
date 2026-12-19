# S31 项目进展与功能清单

本页记录开发分支 `dev/phase1-media` 截至 [43571eb](https://github.com/whq567/s31_filemgr_gsp/commit/43571eb) 的功能。版本以提交号为准。使用新版编辑器时，请搭配同一分支的固件。

**当前进度**　项目已从 TF 卡文件管理器扩展为带本地音视频、阅读、相册、无线传输、语音桌宠和时钟的触屏桌面。最新一轮已完成阅读交互调整、六个应用布局页和正文外观编辑。固件已在开发板启动，旧主题能加载。新增页面仍需要逐项真机验收。

[编辑器图文手册](ui-editor.md) · [项目 README](../README.md) · [角色卡与养成](pet-character-care.md) · [罗小黑主题](../theme/luo-xiaohei/README.md)

## 从最初版本到当前版本

下表按仓库历史归纳。每行链接指向该阶段的代表性提交，可从提交页查看实际代码变化。

| 阶段 | 交付内容 | 代表提交 |
|---|---|---|
| 1 · 桌面与媒体基础 | 文件管理、音乐、视频、桌宠及布局编辑器。MJPEG AVI 支持 OpenDML 大文件和跨段跳转 | [92d68a9](https://github.com/whq567/s31_filemgr_gsp/commit/92d68a9) |
| 2 · 长视频与媒体库 | 转换器默认 30 fps、自动分段、连续时间轴、断点恢复、PSRAM 媒体列表、蓝牙断开暂停及播放统计 | [a2099ae](https://github.com/whq567/s31_filemgr_gsp/commit/a2099ae) · [0c213cf](https://github.com/whq567/s31_filemgr_gsp/commit/0c213cf) |
| 3 · 系统基础设施 | 配置校验与备份、按需加载提示音、异常启动恢复、轮转日志、应用生命周期和统一资源读取 | [a309074](https://github.com/whq567/s31_filemgr_gsp/commit/a309074) · [8d55ffb](https://github.com/whq567/s31_filemgr_gsp/commit/8d55ffb) |
| 4 · 传感器与时钟 | 电量、环境光、磁场变化检测，系统设置整合，模拟钟、暗屏待机、离线校时 | [071cbf1](https://github.com/whq567/s31_filemgr_gsp/commit/071cbf1) · [79c4702](https://github.com/whq567/s31_filemgr_gsp/commit/79c4702) |
| 5 · 语音对话 | 设备通过 HTTPS 转写和流式对话、云端合成、蓝牙播报，长按录音和取消 | [38d446c](https://github.com/whq567/s31_filemgr_gsp/commit/38d446c) · [53ffdf8](https://github.com/whq567/s31_filemgr_gsp/commit/53ffdf8) |
| 6 · 无线与功耗 | 保存网络重试、蓝牙换设备、按负载调整 CPU、射频功率限制，视频进入时处理后台音乐 | [c29dcbf](https://github.com/whq567/s31_filemgr_gsp/commit/c29dcbf) · [9db6eb1](https://github.com/whq567/s31_filemgr_gsp/commit/9db6eb1) · [a6b6813](https://github.com/whq567/s31_filemgr_gsp/commit/a6b6813) |
| 7 · 电子书 | EPUB、TXT、长篇章节索引、目录跳转、字号、封面、收藏、书签、搜索、插图和自动翻页 | [2d6937f](https://github.com/whq567/s31_filemgr_gsp/commit/2d6937f) · [dd9b89b](https://github.com/whq567/s31_filemgr_gsp/commit/dd9b89b) · [d5a5cb0](https://github.com/whq567/s31_filemgr_gsp/commit/d5a5cb0) |
| 8 · 相册与传输 | 局域网文件传输、缩略图、看图、幻灯片和桌面壁纸，电脑端集中管理工具 | [e82b384](https://github.com/whq567/s31_filemgr_gsp/commit/e82b384) · [514618d](https://github.com/whq567/s31_filemgr_gsp/commit/514618d) |
| 9 · 最新交互与主题 | 阅读移入首页、修复手势和大字号，扩展至 13 个布局页，加入正文配置与罗小黑主题包 | [6ea3849](https://github.com/whq567/s31_filemgr_gsp/commit/6ea3849) · [43571eb](https://github.com/whq567/s31_filemgr_gsp/commit/43571eb) |

## 现在可以做什么

### 桌面、文件和系统

- 默认首页有文件管理、音乐、视频、设置和阅读。左右滑动可到应用磁贴和时钟页。相册、无线传输、桌宠、时钟也能绑定到首页动作。
- 文件管理器支持浏览目录、新建文件夹、查看属性、长按重命名或移动、二次确认删除、连续翻页和查看卡容量。可以从文件列表直接打开支持的书籍。
- 从屏幕顶部下拉可调亮度和音量、开关 Wi-Fi 与蓝牙。系统设置包含网络、蓝牙连接、重新扫描、关于及传感器信息。可切换环境光自动调光。
- 时钟支持 UTC+8 手动设置、联网校时、模拟表盘和立即待机。自动待机可关闭或选择 30、60、120、300 秒。待机表盘仍需显示屏工作。
- 设置文件支持校验、备份及延迟写入。启动恢复和轮转日志用于排查异常。应用打开、隐藏和覆盖层由统一路由管理。

### 音乐和视频

- 音乐支持 MP3、WAV 和 FLAC。通过经典蓝牙 A2DP 输出到耳机或音箱。可查看封面和歌词，操作列表、进度、音量与播放模式。进入视频时停止后台音乐并保留曲目位置。
- 视频优先使用 MJPEG AVI，保留 H.264 MP4 兼容播放。支持播放列表、拖动定位、画面适配、循环、分辨率上限及断点续播。
- 电脑转换器支持自动分段。把同一次转换生成的分段按原名放在同一目录，可在设备上作为一个条目播放。**连续播放**是在分段边界自动接上下一段，**断点续播**是退出后重开恢复位置，两者需要分别验证。

### 阅读、相册与无线传输

- 书架可扫描 TF 卡根目录和 `Books/` 中的 EPUB 与 UTF-8 TXT。支持按需加载章节、封面、插图、最近阅读、收藏、书签、目录跳转、章节搜索、全文搜索和取消搜索。
- 阅读支持沉浸显示、点击或水平滑动翻页、上滑菜单、顶部下拉、字号切换、阅读位置记忆、外观设置和自动翻页。当前 EPUB 上限为 16,384 个章节索引项，单个章节解压上限为 1 MiB。超大单章仍可能触发限制。
- 相册扫描 `Pictures/`、`DCIM/` 和 `Photos/` 中的 JPEG、PNG。支持缩略图、切图、缩放、幻灯片、设为壁纸与恢复壁纸。
- 无线传输需要电脑和设备处于互通的局域网。设备开启传输后，在浏览器输入屏幕显示的地址和访问码。服务使用 HTTP 端口 8080，支持指定目录和媒体扩展名，退出或空闲十分钟后停止。传输范围不包含任意配置文件。

### 桌宠与联网

- 离线使用「嗨乐鑫」唤醒，或点按聆听。支持「喂食」「休息」「摸摸头」「打开视频」「打开音乐」「打开文件管理器」。角色卡配置台词、立绘、互动冷却和外观。
- 联网对话支持长按录音、松开发送、上滑取消，录音上限可在 5–60 秒之间设置。设备可调用转写、聊天和语音合成服务，也可走电脑网关。云端播报需要可用的蓝牙音频设备。
- 配置时分别确认语音转文字、文本对话和文字转语音的服务能力。只配置文本聊天接口不能完成整条语音链路。模拟接收用于验证电脑能否收到请求。
- 电脑端可预览角色状态、模拟互动、导入导出角色卡、批量转换图片。布局、角色和阅读外观可分开交付。

## 验证记录与尚待完成的工作

| 项目 | 已有证据 | 下一步验收 |
|---|---|---|
| 新版 UI 编辑器 | 3,033 项浏览器检查通过，默认导出与内置主题一致。默认、编辑后和旧版罗小黑主题通过主机 LVGL 测试 | 用自定义图案真机检查新页面的点击、遮挡及状态变化 |
| 固件 | ESP-IDF v6.1.1、目标 esp32s31。最近一次应用镜像约 6.19 MiB，8 MiB 应用分区剩余约 23%。烧录校验通过，串口确认旧主题加载和新增页面回退 | 在 TF 卡换上完整新版主题后再验证，尤其是看图、传输和阅读 |
| 阅读 | 手势分类、分页及放大中文字形测试通过。使用现有 24 px 字库逐字放大，避免完整 32 px 字库导致分区溢出 | 连读长篇，切换字号后检查正文、跨章、书签和位置恢复 |
| 视频 | 用户曾确认小文件 30 fps AVI、长片跨段、合并进度条及自动接续。MP4 可播放 | 记录不同码率下的帧率、跳帧和音画偏差，重点覆盖 Wi-Fi 与蓝牙同时开启 |
| 桌宠和无线 | 用户曾确认离线指令、联网回复及蓝牙播报，亦反馈过连接失败和重启 | 连续多轮对话、断网恢复、耳机切换和蓝牙重连仍需回归 |
| 电量与功耗 | 已接入 CW2015 唤醒、自动调光和磁场变化检测。PSRAM 降至 100 MHz 曾花屏，已恢复 200 MHz | 确认电量不再显示 `--%`，记录温度与功耗。摇动联动桌宠仍待接入 |

**尚未作为已交付功能列入**　EPUB 云端听书、独立天气查询服务、任意应用的全界面自由编辑。现有桌宠语音播报与电子书自动翻页可分别使用。

## 维护入口

| 需要排查 | 首先查看 |
|---|---|
| 桌面、动作绑定与主题 | [home.c](../main/home.c)、[theme.c](../main/theme.c)、[theme_ui.c](../main/theme_ui.c)、[默认主题](../main/theme.json) |
| 应用切换、设置和故障日志 | [apps.c](../main/apps.c)、[appcfg.c](../main/appcfg.c)、[sys_diag.c](../main/sys_diag.c) |
| 音视频与转换 | [music_player.c](../main/music_player.c)、[video_player.c](../main/video_player.c)、[转换脚本](../tools/convert_video.ps1) |
| 书架和阅读 | [books.c](../main/books.c)、[book_core.c](../main/book_core.c)、[books_library.inc](../main/books_library.inc) |
| 相册和无线传输 | [gallery.c](../main/gallery.c)、[transfer.c](../main/transfer.c)、[目录与格式限制](../main/transfer_path.h) |
| 桌宠、云端与时钟 | [pet.c](../main/pet.c)、[pet_cloud.c](../main/pet_cloud.c)、[desk_clock.c](../main/desk_clock.c) |
| 编辑器和测试 | [编辑器](../tools/layout_editor.html)、[本机工具服务](../tools/editor_host.py)、[浏览器回归测试](../tools/tests/editor_v6.mjs)、[主题测试](../tools/tests/theme_v6.c) |

排障时优先保留复现步骤、固件提交号、主题版本和串口时间点。TF 卡日志位于 `diagnostics/system.log` 和 `diagnostics/system.old`。分享记录前移除凭据、访问码和私人内容，尤其不要上传 `config/pet_cloud.txt`。
