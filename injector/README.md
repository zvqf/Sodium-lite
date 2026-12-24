# Sodium Injector

Source of `SodiumInjector.exe`: the injector of Sodium Lite and its Minecraft version switcher (C++17, Dear ImGui).
The source of `SodiumLite.dll` is not included.

- `main.cpp`: window, injection, updates from the releases of this repository
- `version.cpp`: version switcher (worlds backup, installation by Windows)
- `gdk.cpp`: list of versions ([GdkLinks](https://github.com/MinecraftBedrockArchiver/GdkLinks), MIT) and download of the official packages from Microsoft. You need to own Minecraft.

## Build

CMake and MinGW-w64 (MSYS2 `ucrt64`), from the root of the repository:

```
cmake -B build -G "MinGW Makefiles"
cmake --build build -j
```

The result is `build/SodiumInjector.exe`. Code comments are in French. Dear ImGui is under the MIT license (`third_party/imgui/LICENSE.txt`).
