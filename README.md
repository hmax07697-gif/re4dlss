# RE4DLSS, NVIDIA-only trim

Unofficial trimmed build of [RE4DLSS](https://github.com/GreatDanish1026/RE4DLSS) 2.1.0 by GreatDanish (MIT).
REFramework plugin, no ReShade. **Not yet built with MSVC or tested in game.**

Kept: DLSS, DLAA, Ray Reconstruction, path tracing, DLSS frame generation, Reflex.
Removed: FSR upscaling, FSR frame generation, the frame capture tool, debug captures.

## Build
Push to your own GitHub repository and download the `RE4DLSS` artifact from the Actions tab,
or run `.\build.ps1` with Visual Studio 2022 C++ tools installed.

## Install
1. Install the original RE4DLSS 2.1.0 (it supplies REFramework and NVIDIA's DLLs).
2. With the game closed, replace `reframework\plugins\RE4DLSS.dll` with the one you built.
3. Keep a copy of the original DLL so you can switch back.
4. Turn FSR 2 on in the game's graphics settings. Settings are in REFramework's menu (Insert).

The `amd_fidelityfx_*.dll` files from the original package are no longer used and can be deleted.
