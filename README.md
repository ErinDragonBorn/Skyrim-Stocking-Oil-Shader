# Skyrim-Stocking-Oil-Shader (Standalone SKSE Plugin)

Repository: https://github.com/ErinDragonBorn/Skyrim-Stocking-Oil-Shader

A standalone, zero-dependency SKSE plugin for **Skyrim SE (1.5.97) & AE (1.6.x)** that renders real-time anisotropic oil-sheen and grazing-angle contour shading on stockings, latex/silk garments, body/face, and SlaveTats / RaceMenu overlays.

Works on **Vanilla**, **ENB**, **Community Shaders**, and **Open Shaders** — with **zero `.hlsl` file overrides** and **zero shader cache recompilation**.

## Features
- **100% Standalone D3D11 Overlay**: Embeds a precompiled `ps_5_0` pixel shader (`shaders/StockingOilOverlay.hlsl`) inside `StockingOil.dll` and renders a lightweight overlay pass via `ID3D11DeviceContext::DrawIndexed`, reading Skyrim's native `PerGeometry` (`cb2`) lighting and `t14` shadow mask.
- **ENB / FrameGen Safe**: Automatically detects proxy `d3d11.dll` (ENB) and DX12 Frame Generation swapchains, binding directly through `BSGraphics::Renderer` without hooking ENB binaries.
- **Universal SE & AE**: Single DLL (`SKSEPlugin_Load`, `SKSEPlugin_Query`, `SKSEPlugin_Version`) supporting SE 1.5.97 and AE 1.6.x via Address Library.
- **Live In-Game UI (SKSE Menu Framework)**:
  - Auto-detects equipped armor parts (with ESP names via `BipedAnim`) and SlaveTats overlays, with cyan hover highlighting.
  - Independent per-garment presets and live sliders.
  - Press-any-key hotkey binding and auto-discovered JSON language packs in `SKSE\Plugins\StockingOil Language\`.

## Building from Source
1. Open an **x64 Native Tools Command Prompt for VS 2022** (with Windows SDK `fxc.exe`).
2. Run `build.bat` to compile `shaders\StockingOilOverlay.hlsl` and link `build\StockingOil.dll`.

## Credits
- Optical concept inspired by Demonstar-'s Fallout 4 StockingOil Shader (with permission).
- Uses [MinHook](https://github.com/TsudaKageyu/minhook), [Dear ImGui](https://github.com/ocornut/imgui), and [nlohmann/json](https://github.com/nlohmann/json).
