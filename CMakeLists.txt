cmake_minimum_required(VERSION 3.15)
project(sodium_injector C CXX RC)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

# SodiumInjector.exe: injector + Minecraft version switcher. The source of SodiumLite.dll is not included.
set(IMGUI third_party/imgui)
add_executable(sodium_injector WIN32 injector/main.cpp injector/version.cpp injector/gdk.cpp
               ${IMGUI}/imgui.cpp ${IMGUI}/imgui_draw.cpp ${IMGUI}/imgui_tables.cpp ${IMGUI}/imgui_widgets.cpp
               ${IMGUI}/backends/imgui_impl_win32.cpp ${IMGUI}/backends/imgui_impl_dx11.cpp res/sodium.rc)
target_include_directories(sodium_injector PRIVATE ${IMGUI} ${IMGUI}/backends)
target_link_libraries(sodium_injector d3d11 dxgi d3dcompiler gdi32 user32 dwmapi shell32 ole32 advapi32 imm32 version uuid winhttp bcrypt)
set_target_properties(sodium_injector PROPERTIES OUTPUT_NAME "SodiumInjector")
if(MINGW)
  target_link_options(sodium_injector PRIVATE -static)
endif()
