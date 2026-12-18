# 配置与媒体库离线测试

在工程根目录运行。需要本机 GCC、Ninja、CMake、Python 3.9+ 及工程依赖中的 LVGL 8.4。请使用保留断言的默认构建类型。

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tools/tests/appcfg_test.ps1 -RequireCompiler
python -B tools/tests/test_s31_settings.py
cmake -G Ninja -S tools/tests -B build/host-lvgl
cmake --build build/host-lvgl --target media_test
./build/host-lvgl/media_test.exe
gcc -std=c11 -O2 -Imain -Imanaged_components/espressif__cjson/cJSON tools/pet/test_pet_care.c main/pet_care.c managed_components/espressif__cjson/cJSON/cJSON.c -o build/pet_test.exe
./build/pet_test.exe tools/pet/pet.example.json
```

媒体测试用模拟 PSRAM 和主机 LVGL 检查扩容、内存不足、乱序分段、缺段、全片时间映射、断点淘汰和长列表滚动选中。实机还需验证真实 TF 卡写入和断电恢复、长视频跨段重启续播、MP4 定位、蓝牙并发、桌宠 NVS 备份回退。

# 主题 v6 离线验证

从工程根目录运行。测试使用独立临时 Edge 配置，不打开串口或写入 TF 卡。浏览器测试覆盖七个布局页签和桌宠工作区，包括角色卡导入导出、立绘转换、表情预览及养成模拟。依赖 Node.js 22 以上和 Edge，支持 WebSocket 的 Node.js 20 版本也可加 `--experimental-websocket` 运行。其他 Chromium 可通过环境变量 `EDGE_PATH` 指定。

```powershell
node tools/tests/editor_v6.mjs
```

输出位于 `build/`，包括浏览器截图、默认 JSON、带图案和非默认亮度的编辑样例、桌宠角色包 `tested-pet.zip`，以及主机 C 测试使用的 `theme_bytes.inc`。默认导出与内嵌主题逐字节比对。如主动变更默认布局，请先核对差异再更新 `main/theme.json`。

使用 MinGW GCC、CMake 和 Ninja 可运行固件解析器及 LVGL 8.4 控件测试。确保三个工具均在 PATH 中，并已通过 ESP-IDF 获取工程依赖。

```powershell
cmake -G Ninja -S tools/tests -B build/host-lvgl
cmake --build build/host-lvgl
./build/host-lvgl/theme_test.exe main/theme.json 6
./build/host-lvgl/theme_test.exe build/edited-v6.json 6-edit
```

测试直接编译 `main/theme.c`、`main/theme_ui.c`、项目中文字库和 LVGL。它向示例按钮发送点击事件，验证回调参数、布局、亮度和选中色，检查 PNG 透明像素并生成四张菜单 BMP。也可以用原始 v5 默认主题和无首页的 v3 测试文件分别传入 5 和 3。开发板上的触摸、蓝牙、真实屏幕与视频帧率需要另行实测。

应用注册、生命周期、TF 与 Flash 资源接口的测试见[第四阶段接入指南](phase4.md)。
