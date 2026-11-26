# HoloInternal - Hytic

Client-side visual tweaks for hololive Dreams (Unity 6, IL2CPP), with an in-game ImGui menu.

> **This project is vibecoded.** It was written with an AI coding assistant and tested by
> hand in-game. It works on my machine, but expect rough edges, and read the code before you
> trust it.

## No prebuilt DLL

This repo has **no compiled DLL**, on purpose. If you want to use it, build it yourself from
source (instructions below). If you can't do that, this project isn't for you.

## What it does

Everything here only changes what **your own screen** shows. Nothing is sent to the server, and
it doesn't touch gameplay, currency, the shop or other players.

| Feature | Notes |
|---|---|
| **Custom FOV** | Hooks Unity's native `Camera.set_fieldOfView` so Cinemachine can't reset it |
| **FPS unlock** | vSync off, uncapped (or set a cap in `cfg`) |
| **Render scale** | 0.5x - 2.0x (the game's upscaler may override it) |
| **Hide UI** | Disables the game's UI canvases, for clean screenshots |
| **Post-processing off** | Bloom, depth of field, motion blur, film grain, chromatic aberration, lens and screen effects; color grading and lighting are left alone |
| **Time of day** | Sunrise / noon / sunset / night / custom hour, using the game's own sky functions |
| **Day/night flasher** | Rapidly switches between day and night. **Warning: flashing lights** |
| **Custom skyboxes** | Load your own 360° panoramas (see below) |
| **Class dumper** | Writes the game's classes, fields and methods to `dump.txt` (F1) |

## Use at your own risk

hololive Dreams is an online game with an anti-cheat (ACTk). Injecting **any** DLL breaks its
terms of service, and your account can be flagged or banned, even for purely visual changes.
I'm not responsible for what happens to your account.

## Building

You need a 64-bit MinGW-w64 GCC. [w64devkit](https://github.com/skeeto/w64devkit) works
without an installer:

1. Extract w64devkit to `%LOCALAPPDATA%\w64devkit` (so `%LOCALAPPDATA%\w64devkit\bin\g++.exe` exists).
2. Run `build_mingw.bat`.
3. The output is `build\holointernal.dll`.

`build.bat` is an alternative for MSVC (Visual Studio Build Tools with the C++ workload).

## Usage

1. Start the game and get past the title screen.
2. Inject `holointernal.dll` with any standard x64 `LoadLibrary` injector.
3. A console window titled **HoloInternal - Hytic** opens. Press **INS** to open the menu.
4. Use the **Unload** button in the menu, or press **END**, to remove it. Every setting is
   restored when it unloads.

The game must be running on **Direct3D 11** (the default) for the menu to show.

A log is written to `holointernal.log` next to the DLL. If something breaks, look there first.

## Custom skyboxes

Put **equirectangular** (360° x 180°, 2:1) PNG or JPG images in a `skyboxes` folder next to the
DLL. Then in the menu, go to **Custom skybox**, pick one and click **Apply**. **Rotation** and
**Brightness** are adjustable, and **Restore game sky** brings the original back.

Two images are included in `build/skyboxes/`:
- `purple_stars.png`: a purple starry night with a nebula band.
- `test_grid.png`: a labelled grid for checking that the sky is the right way up.

The skybox uses the game's own sky shader (`Hidden/Vision/Sky`). The game's lighting still comes
from its own time-of-day system, so a night sky in daytime will still look daytime-lit.

## Project layout

```
src/
  dllmain.cpp      entry point, hotkey loop, ImGui menu, class dumper
  features.h       FOV, FPS, hide UI, post-processing, render scale, time of day, cursor
  skybox.h         custom skybox loading (WIC) and material setup
  overlay.h        D3D11 Present hook + ImGui overlay
  unity.h          IL2CPP call helpers + main-thread dispatcher
  il2cpp_api.h     IL2CPP export bindings
  log.h            console + file logging
  holo_imconfig.h  ImGui config (asserts are logged instead of aborting)
third_party/
  minhook/         MinHook (BSD 2-Clause)
  imgui/           Dear ImGui (MIT)
```

## How it works (short version)

- **IL2CPP:** game classes and methods are looked up at runtime through `GameAssembly.dll`'s
  exported `il2cpp_*` API, so there are no hardcoded offsets.
- **Main thread:** most Unity APIs only work on the main thread, so the DLL hooks the native
  `Time.deltaTime` getter and runs queued work from inside it once per frame.
- **Overlay:** the menu is drawn by hooking `IDXGISwapChain::Present` on Unity's render thread.
  Window input is queued and fed to ImGui on the render thread, so the game's main thread never
  waits on it (waiting caused freezes in early versions).

## Credits

- **[Hytic](https://github.com/hytic)**: creator of HoloInternal
- [MinHook](https://github.com/TsudaKageyu/minhook) by Tsuda Kageyu (BSD 2-Clause), see `third_party/minhook/LICENSE.txt`
- [Dear ImGui](https://github.com/ocornut/imgui) by Omar Cornut (MIT), see `third_party/imgui/LICENSE.txt`

Not affiliated with, or endorsed by, COVER Corporation, QualiArts or hololive.
