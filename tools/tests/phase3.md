# 第三阶段 · TF 资源、启动保护与诊断

## 发布与升级

使用 ESP-IDF 构建项目后，把 build/tf-pack/config/pet_prompts 合并到 TF 根目录的 config/pet_prompts。仅需 feed.pcm、rest.pcm、pat.pcm，保留卡内已有配置。Flash 分区表和离线识别、语音合成分区保持原位。

三句原声按台词精确匹配，每次读取一条到 PSRAM，最大 545720 字节。长度与 CRC32 必须匹配 main/prompt_store.c 的清单。更换源文件时同步更新清单并重新编译。缺卡、损坏、分配失败或非默认台词使用本地 TTS。TTS 分区也不可用时仍可看屏幕反馈。新台词可能与上一条尚未释放的音频短暂并存。音频读完由界面定时器回收，切换会话也会释放。

## 恢复机制

保留 RTC 内存的情况下，连续三次在启动稳定标记前出现 panic、看门狗或 CPU 锁死复位，下一次进入安全模式。使用内置主题，跳过 Wi-Fi 和蓝牙自动开启，可手动打开。不会重写无线偏好或删除外部主题。启动满 60 秒并执行界面定时器后清除计数，本次仍处于安全模式。修复外部文件后正常重启。断电、正常复位不累计。此机制无法处理引导程序、硬件或挂载 TF 卡本身的故障。

NVS 初始化失败时保留原分区并跳过无线服务。优先备份、排查 NVS 版本和容量，避免直接清空配对信息。

## 日志

设置 → 关于显示复位原因、当前模式与最近一次日志写入状态。TF 卡 diagnostics/system.log 与 system.old 各最多 64 KiB。后台任务按事件写入，保留最近一份轮转备份。串口保留事件摘要。记录启动后的秒数、固件版本、复位原因、连续早期异常数、安全模式、事件、参数、可用内存和累计丢失数。无网络凭据、语音内容和媒体路径。突然断电可能丢失尚未写入的事件，不含崩溃堆栈。

| 事件 | detail 含义 |
| --- | --- |
| boot / stable | 启动时早期故障次数 / 已稳定 |
| bt_failure | 重试次数，-1 表示旧连接未释放 |
| prompt_fallback | 0 喂食、1 休息、2 摸摸头，原声未加载 |
| video_error | 从列表启动视频失败时的 ESP 错误码 |
| nvs_error | NVS 初始化错误码 |

## 离线验证

在项目目录执行，build 目录应已存在，MinGW bin 已加入 PATH。

```powershell
gcc -std=c11 -Wall -Wextra -Werror -Imain main/prompt_store.c tools/tests/prompt_store_test.c -o build/prompt_test.exe
./build/prompt_test.exe
gcc -std=c11 -Wall -Wextra -Werror -Imain tools/tests/diag_test.c -o build/diag_test.exe
./build/diag_test.exe
```

设备上线后核对三句原声、缺文件回退、退出桌宠后 PSRAM 回收，检查正常启动及稳定日志。用单独的测试固件确认硬件复位时 RTC 保留行为。对比 30 fps AVI 同时开 Wi-Fi 和蓝牙时的帧率与音画同步。
