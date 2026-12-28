# GS RVC Realtime

Standalone Windows x64 C++17 real-time RVC voice changer using native WASAPI and Direct2D — no VST host or ASIO bridge required.

## Requirements

- Windows 10/11 x64
- External 64-bit RVC runtime (`runtime\python.exe`, PyTorch/CUDA, `.pth` model)
- Virtual audio cable (e.g., VB-Audio Virtual Cable) if routing to OBS/Discord/games

## Build

Requires Visual Studio 2022/2026 (Desktop development with C++) and CMake 3.20+:

```powershell
cmake -S . -B build -G "Visual Studio 18 2026" -A x64
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

Output: `build/Release/GSRVCRealtime.exe` + `build/Release/worker/rvc_worker.py`.

## CLI Flags

- `--minimized` — start in system tray
- `--start` — auto-start RVC engine on launch
- `--no-autostart` — skip engine auto-start on launch

## License

GPL-3.0 (see [LICENSE](LICENSE) and [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md))
