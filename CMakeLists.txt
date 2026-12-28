cmake_minimum_required(VERSION 3.24)
project(LiteWallpaper VERSION 0.1.0 LANGUAGES CXX RC)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
# Static runtime: the app is one exe with nothing else to install.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

add_executable(LiteWallpaper WIN32
  src/main.cpp
  src/desktop.cpp
  src/log.cpp
  res/app.rc)

target_compile_definitions(LiteWallpaper PRIVATE
  UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN
  WINVER=0x0A00 _WIN32_WINNT=0x0A00
  APP_VERSION=L"${PROJECT_VERSION}")
target_compile_options(LiteWallpaper PRIVATE /W4 /WX /permissive- /utf-8 $<$<CONFIG:Release>:/GL /Gy>)
# The manifest is embedded through app.rc, so the linker must not add its own.
target_link_options(LiteWallpaper PRIVATE /MANIFEST:NO $<$<CONFIG:Release>:/LTCG /OPT:REF /OPT:ICF /INCREMENTAL:NO>)
target_link_libraries(LiteWallpaper PRIVATE user32 gdi32 shell32 ole32)
