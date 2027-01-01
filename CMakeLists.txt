cmake_minimum_required(VERSION 3.25)

project(XianerShell VERSION 0.1.0 LANGUAGES CXX RC)

if(NOT WIN32)
  message(FATAL_ERROR "XianerShell targets Windows only.")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# 静态链接 CRT：单文件发布，不依赖 VC++ 运行库
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

option(XIANER_BUILD_TESTS "Build console test executables" ON)

# WinRT（蓝牙开关用 Windows.Devices.Radios）：SDK 自带 cppwinrt 头不在默认搜索路径里，
# 在 Windows Kits 的 Include\<版本>\cppwinrt 里找（VS 生成器用目标版本，Ninja/CI 用环境变量或枚举）
if(MSVC)
  set(XIANER_CPPWINRT_INCLUDE "")
  set(_cppwinrt_candidates "")
  if(DEFINED ENV{WindowsSdkDir} AND NOT "$ENV{WindowsSdkDir}" STREQUAL "")
    file(GLOB _found "$ENV{WindowsSdkDir}Include/*/cppwinrt/winrt/base.h")
    list(APPEND _cppwinrt_candidates ${_found})
  endif()
  file(GLOB _found "C:/Program Files (x86)/Windows Kits/10/Include/*/cppwinrt/winrt/base.h")
  list(APPEND _cppwinrt_candidates ${_found})
  if(CMAKE_VS_WINDOWS_TARGET_PLATFORM_VERSION)
    list(APPEND _cppwinrt_candidates
      "C:/Program Files (x86)/Windows Kits/10/Include/${CMAKE_VS_WINDOWS_TARGET_PLATFORM_VERSION}/cppwinrt/winrt/base.h")
  endif()
  if(_cppwinrt_candidates)
    list(SORT _cppwinrt_candidates)
    list(GET _cppwinrt_candidates -1 _cppwinrt_best)
    get_filename_component(_cppwinrt_dir "${_cppwinrt_best}" DIRECTORY)
    get_filename_component(XIANER_CPPWINRT_INCLUDE "${_cppwinrt_dir}" DIRECTORY)
  endif()
endif()

function(xianer_configure_target target)
  target_include_directories(${target} PRIVATE src res)
  if(MSVC AND EXISTS "${XIANER_CPPWINRT_INCLUDE}/winrt/base.h")
    target_include_directories(${target} PRIVATE "${XIANER_CPPWINRT_INCLUDE}")
  endif()
  target_compile_definitions(${target} PRIVATE
    UNICODE
    _UNICODE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
    _WIN32_WINNT=0x0A00
    WINVER=0x0A00
    NTDDI_VERSION=0x0A000000
    APP_VERSION="${PROJECT_VERSION}"
    APP_VERSION_W=L"${PROJECT_VERSION}"
  )
  if(MSVC)
    target_compile_options(${target} PRIVATE
      /W4
      /permissive-
      /utf-8
      /Zc:__cplusplus
      /EHsc
    )
  endif()
endfunction()

# 不依赖 UI 的基础模块：JSON、路径、日志、设置存储（主程序与单元测试共用）
set(XIANER_CORE_SOURCES
  src/core/atlas_packer.cpp
  src/core/json.cpp
  src/platform/log.cpp
  src/platform/monitor.cpp
  src/platform/paths.cpp
  src/services/account.cpp
  src/services/app_index.cpp
  src/services/autostart.cpp
  src/services/desktop_icons.cpp
  src/services/http.cpp
  src/services/asset_cache.cpp
  src/services/lunar.cpp
  src/services/media_session.cpp
  src/services/online_library.cpp
  src/services/quick_controls.cpp
  src/services/settings.cpp
  src/services/spectrum.cpp
  src/services/sysmonitor.cpp
  src/services/taskbar_hide.cpp
  src/services/taskbar_mirror.cpp
  src/services/wallpaper.cpp
  src/services/window_focus.cpp
)

add_executable(XianerShell WIN32
  src/main.cpp
  src/app/App.cpp
  src/core/atlas.cpp
  src/core/renderer.cpp
  src/core/surface.cpp
  src/core/text.cpp
  src/platform/file_dialog.cpp
  src/platform/image_decode.cpp
  src/platform/shell_icon.cpp
  src/platform/tray.cpp
  src/shell/dock_preview.cpp
  src/shell/dock_window.cpp
  src/shell/island_window.cpp
  src/shell/launchpad_window.cpp
  src/shell/panel_window.cpp
  src/shell/spectrum_widget.cpp
  src/shell/tray_panel.cpp
  ${XIANER_CORE_SOURCES}
  res/app.rc
)
xianer_configure_target(XianerShell)
if(MSVC)
  target_link_options(XianerShell PRIVATE
    /SUBSYSTEM:WINDOWS
    /MANIFEST:NO
    /OPT:REF
    /OPT:ICF
  )
endif()
target_link_libraries(XianerShell PRIVATE
  user32
  shell32
  ole32
  d3d11
  dxgi
  d2d1
  dcomp
  dwrite
  windowscodecs
  winhttp
  oleaut32
  dwmapi
  windowsapp
  iphlpapi
  shcore
  pdh
  dxva2
  wlanapi
  msimg32
)
set_target_properties(XianerShell PROPERTIES
  OUTPUT_NAME "Xianer"
)

if(XIANER_BUILD_TESTS)
  enable_testing()
  add_executable(XianerSettingsTests
    tests/settings_tests.cpp
    ${XIANER_CORE_SOURCES}
  )
  xianer_configure_target(XianerSettingsTests)
  target_link_libraries(XianerSettingsTests PRIVATE shell32 ole32 advapi32 winhttp oleaut32 dwmapi windowsapp iphlpapi shcore pdh dxva2 wlanapi)
  add_test(NAME settings COMMAND XianerSettingsTests)
endif()
