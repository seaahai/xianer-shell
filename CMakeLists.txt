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

add_executable(XianerShell WIN32
  src/main.cpp
  src/app/App.cpp
  src/core/renderer.cpp
  src/core/surface.cpp
  src/platform/log.cpp
  src/platform/shell_icon.cpp
  src/platform/tray.cpp
  src/shell/dock_window.cpp
  res/app.rc
)

target_include_directories(XianerShell PRIVATE src res)

target_compile_definitions(XianerShell PRIVATE
  UNICODE
  _UNICODE
  NOMINMAX
  WIN32_LEAN_AND_MEAN
  _WIN32_WINNT=0x0A00
  WINVER=0x0A00
  APP_VERSION="${PROJECT_VERSION}"
  APP_VERSION_W=L"${PROJECT_VERSION}"
)

if(MSVC)
  target_compile_options(XianerShell PRIVATE
    /W4
    /permissive-
    /utf-8
    /Zc:__cplusplus
    /EHsc
  )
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
)

set_target_properties(XianerShell PROPERTIES
  OUTPUT_NAME "XianerShell"
)
