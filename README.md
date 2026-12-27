# GS RVC Realtime

面向 Windows x64 的原生 C++17 独立实时 RVC 变声程序，**无需 Cantabile、KoordASIO 或任何 VST 宿主**。

## 特性

- **零宿主 / 零 ASIO 桥接**：原生 Windows WASAPI 共享事件驱动音频引擎，直接将选定麦克风（如 NVIDIA Broadcast / USB 麦）桥接到虚拟声卡（如 `CABLE Input (VB-Audio Virtual Cable)`），支持跨设备时钟漂移抑制、设备热插拔重连与防削波软限幅。
- **保留全部 0.1.4 实时保护机制**：
  - 共享内存 + Windows Event 零拷贝 IPC（复用外部 RVC Python + CUDA 推理进程）
  - Windows Job Object 进程托管（主程序异常退出时自动回收 Python/CUDA 进程，不泄漏显存）
  - 可配置最大可接受延迟 (`MAX ACCEPTABLE LATENCY`) 超时丢弃，游戏高负载下不会越积越慢
  - `D3DKMT` GPU 高调度优先级 (`GPU PRIORITY`) 请求与回读
- **极简原生 Direct2D 窗口 + 系统托盘**：
  - 实时滑块调参（支持拖拽、滚轮微调、双击输入精确数值、右键重置默认）
  - 实时输入/输出电平表、推理耗时 / 音频年龄 / 丢帧统计
  - 托盘图标颜色直接显示状态（灰=关闭，黄=加载，绿=就绪，红=错误）
  - 最小化/关闭到托盘时零界面渲染开销
  - 首次运行自动迁移 `%LOCALAPPDATA%\RVCRealtime\settings.ini` 参数和 `.KoordASIO.toml` 输出设备配置

## 命令行参数

- `--minimized` / `/minimized`：启动后直接进入系统托盘
- `--start` / `/start`：强制启动时开启 RVC 引擎
- `--no-autostart`：本次启动不自动开启 RVC 引擎

## 构建

需要 Visual Studio 2022/2026（C++ 桌面开发）与 CMake 3.20+：

```powershell
cmake -S . -B build -G "Visual Studio 18 2026" -A x64
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

构建产物位于 `build/Release/GSRVCRealtime.exe` 与同级目录的 `worker/rvc_worker.py`。
