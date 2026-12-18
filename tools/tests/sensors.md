# 第二条 I²C 总线与系统设置

本固件的触摸控制器使用 I2C_NUM_0，SDA 12、SCL 11。传感器使用 I2C_NUM_1，SDA 42、SCL 43，400 kHz。沿用相邻工程 s31_sensor_web 的板级引脚，控制器编号依现有触摸配置分配。

| 设备 | 读数及用途 |
| --- | --- |
| CW2015，0x62 | 100 kHz，每 5 秒读取 VERSION、MODE、VCELL、SOC。确认 MODE 为 0xC0 时写 0x00 唤醒，下次重新采样。不改电池曲线。无效电压、休眠、百分比越界或读失败显示 --。没有独立充电状态输入。 |
| BH1750，0x23 | 连续高分辨率，首次等待 200 ms，之后约每半秒采样。自动亮度按 0、10、50、200、600、2000 lx 对应 12、20、35、55、75、100% 插值。 |
| QMC5883P，0x2C | 正常模式 50 Hz，±8 G。每 40 ms 左右取一次有效三轴值，忽略溢出数据。 |

系统设置底部直接显示读数和自动亮度开关。原有主题的按钮保持横向位置和样式，超出上方区域时纵向压缩。新信息区由固件绘制。自动亮度默认关，auto_light 保存到 TF 卡共享配置。自动调节不会覆盖手动亮度，关闭开关后恢复之前的手动值，拖动快捷滑杆时转为手动。光照无效时维持当前亮度，开关显示等待。传感器任务不操作 LVGL。

摇动依据磁场变化判断，不能可靠识别无转动的平移，外部磁体也可能产生误判。初始门槛 120 mG、释放 45 mG，1 秒内至少三次交替摆动，冷却 2 秒。参数集中在 main/shake.h，仍需校准。系统设置显示本次开机累计次数，未触发桌宠。后续桌宠进入前台时记录 sensors_read().shake_count，之后计数变化才响应，避免重放旧动作。

## 主机验证

参照 README.md 构建 LVGL 主机测试，再运行以下命令。

```powershell
ctest --test-dir build/host-lvgl --output-on-failure
./build/host-lvgl/theme_test.exe main/theme.json 6
./build/host-lvgl/theme_test.exe build/edited-v6.json 6-edit
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools/tests/appcfg_test.ps1 -RequireCompiler
```

渲染测试使用模拟读数。摇动测试覆盖噪声、转向、尖峰、冷却、断采、时间回绕和极值。以上验证不包含真实 I²C 通信。

## 上板检查

1. 检查触摸和系统设置，确认电池电压合理、桌面百分比与设置页一致。无效读数不应被当成电量耗尽。
2. 先设置手动亮度，开启自动，遮挡并移开遮挡物。检查渐变、恒定光下是否闪烁、关闭后是否还原。开关重启保存需要可写 TF 卡。
3. 在远离磁铁和扬声器处分别静置、单次转向和连续往返摆动，记录误报漏报。结合摇动次数和串口 Shake candidate 校准阈值。对比 Wi-Fi 和蓝牙开启时 30 fps AVI 跳帧及触控情况。

寄存器参考 [QMC5883P 驱动](https://github.com/adafruit/Adafruit_CircuitPython_QMC5883P/blob/main/adafruit_qmc5883p.py) 与 [CW2015 驱动](https://github.com/torvalds/linux/blob/master/drivers/power/supply/cw2015_battery.c)。
