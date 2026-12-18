# 第四阶段 · 应用接入与资源读取

## 新增应用

1. 在 [app_router.h](../../main/app_router.h) 的 APP_COUNT 之前加 ID。新增前台应用放在 APP_SETTINGS 之前。把实现文件加入 main/CMakeLists.txt。
2. 在 [apps.c](../../main/apps.c) 的 builtin 数组添加注册项。注册信息会被复制，名称字符串要保持有效。apps_start 在页面初始化后运行一次，注册失败时停止启动。
3. 在桌面或语音入口调用 app_open(id)。在 LVGL 线程内执行，其他任务通过消息交给 UI。显示、隐藏回调内禁止再次切换。返回桌面使用 app_open(APP_HOME)。
4. 更新 tools/tests/apps_test.c 中的回调替身和目标列表。如需编辑器增加新磁贴，再扩展主题动作的解析和导出。

示例注册项如下，使用实际应用 ID 和回调替换示例名。

```c
[APP_READER] = {"阅读", false, reader_prepare, reader_show, reader_hide},
```

prepare 可为空。可能失败的准备动作应在这里检查，失败时自行释放临时资源并返回 false，旧页面会保留。切换成功时先执行旧页面的 hide，再更新 app_current()，最后执行 show。打开同一个前台应用不会重复执行。覆盖层仅执行准备和显示，关闭与返回由原有页面管理，路由器不维护弹窗历史。

| 类型 | 当前行为 |
|---|---|
| 桌面 | 保留页面和状态栏，重新显示时刷新 |
| 文件管理 | 退出关闭预览，释放图片与文本缓冲 |
| 音乐 | 隐藏时保留播放，清理封面与背景，返回时重载 |
| 视频 | 首次显示时加载背景。退出保存进度、停止解码、释放帧缓冲及背景 |
| 桌宠 | 首次打开创建工作任务。退出停止会话，暂停界面计时器，释放立绘与语音。已提交的录音由网关任务在请求结束时释放 |
| 覆盖层 | 设置、Wi-Fi、蓝牙、蓝牙输出选择、关于、快捷设置均保留原前台 |

播放器初始化和媒体扫描仍在启动阶段完成，确保音频服务、重新扫描及配置恢复可用。桌宠语音任务在首次使用后保留，避免快速重开时重复创建。页面隐藏不会自动删除整个 LVGL 对象树。

## 资源接口

[app_resource.h](../../main/app_resource.h) 提供只读接口。TF 卡支持 `tf:/pet/example.gif` 和 `/sdcard/pet/example.gif` 两种写法，拒绝空路径段、点路径段和反斜杠。当前未挂载 NAND。

| 接口 | 用途及释放方式 |
|---|---|
| resource_open | 以二进制模式打开 TF 文件，适合媒体流和预览，调用者 fclose |
| resource_read | 有大小上限的整文件读取，优先 PSRAM。大于 4096 字节的分配不回退内部 RAM。结果末尾补零，文本模式拒绝内嵌零，调用者 free |
| resource_builtin | 返回 Flash 内置 theme.json 的只读地址，不释放 |
| resource_prompt | 按索引读原声并校验 CRC，成功后交给播放模块回收，失败时调用方使用本地合成 |

应用负责资源有效期。GIF 解码器持续引用输入数据，关闭解码器后才能释放。大文件 AVI 继续走 FatFs 专用流式路径。配置写入、日志、NVS、语音模型映射沿用专用接口。

## 主机回归

在项目根目录执行，使用已配置的 MinGW、Ninja 及 CMake。无需接板。

```powershell
cmake -G Ninja -S tools/tests -B build/host-lvgl
cmake --build build/host-lvgl --target app_router_test apps_test resource_test
ctest --test-dir build/host-lvgl --output-on-failure
```

app_router_test 检查注册、回调顺序、准备失败、重入与覆盖层。apps_test 链接真实注册表和模拟 UI，核对桌面、桌宠、播放器与设置的回调绑定。resource_test 将 TF 根目录映射到工程根目录，检查路径、读取上限、文本和二进制处理。真实 LVGL 主题测试见 [README](README.md)。

## 设备上线后验收

- 音乐播放时返回桌面，依次打开文件预览、设置和蓝牙输出，确认音乐播放与进度正常。
- 播放分段 AVI，返回再进入，检查续播及背景重载。重复切换音乐与视频，比较 PSRAM 剩余量和最大连续块。
- 用桌宠语音分别打开音乐、视频和文件管理，确认返回桌面且没有旧立绘或语音残留。
- 在录音中途、等待网关响应期间退出并重开桌宠，核对录音内存释放和旧回复隔离。检查缺卡时内置主题和合成语音回退。
