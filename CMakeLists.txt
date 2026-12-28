cmake_minimum_required(VERSION 3.24)
project(Livescape VERSION 0.10.1 LANGUAGES CXX RC)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
# Static runtime: the app is one exe with nothing else to install.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

set(UPDATE_REPO "developer-void117/LiteWallpaper" CACHE STRING "GitHub repository checked for updates")
# The page was called LiteWallpaper until 0.9.0. GitHub forwards the old address, so both work.
set(UPDATE_ASSET "Livescape.exe" CACHE STRING "Release file downloaded by the updater")

set(APP_ID "Livescape" CACHE STRING "Name for the data folder, startup entry and single-instance check; change it to test beside an installed copy")

set(OLD_APP_ID "LiteWallpaper" CACHE STRING "Name used before 0.9.0; an installed copy of it is moved over")

add_executable(Livescape WIN32
  src/main.cpp
  src/accessibility.cpp
  src/app.cpp
  src/desktop.cpp
  src/install.cpp
  src/json.cpp
  src/log.cpp
  src/main_window.cpp
  src/monitors.cpp
  src/mood.cpp
  src/open_apps.cpp
  src/optimizer.cpp
  src/player.cpp
  src/settings.cpp
  src/thumbnails.cpp
  src/updater.cpp
  res/app.rc)

set_source_files_properties(res/app.rc PROPERTIES OBJECT_DEPENDS
  "${CMAKE_SOURCE_DIR}/res/app.ico;${CMAKE_SOURCE_DIR}/res/app.manifest")
target_compile_definitions(Livescape PRIVATE
  UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN
  WINVER=0x0A00 _WIN32_WINNT=0x0A00
  $<$<COMPILE_LANGUAGE:CXX>:APP_VERSION=L"${PROJECT_VERSION}">
  $<$<COMPILE_LANGUAGE:CXX>:APP_ID=L"${APP_ID}">
  $<$<COMPILE_LANGUAGE:CXX>:OLD_APP_ID=L"${OLD_APP_ID}">
  $<$<COMPILE_LANGUAGE:CXX>:UPDATE_REPO=L"${UPDATE_REPO}">
  $<$<COMPILE_LANGUAGE:CXX>:UPDATE_ASSET=L"${UPDATE_ASSET}">
  $<$<COMPILE_LANGUAGE:RC>:APP_VERSION_COMMAS=${PROJECT_VERSION_MAJOR},${PROJECT_VERSION_MINOR},${PROJECT_VERSION_PATCH}>)
target_compile_options(Livescape PRIVATE 
  $<$<COMPILE_LANGUAGE:CXX>:/W4 /WX /permissive- /utf-8 /EHsc>
  $<$<AND:$<COMPILE_LANGUAGE:CXX>,$<CONFIG:Release>>:/GL /Gy>)
# The manifest is embedded through app.rc, so the linker must not add its own.
target_link_options(Livescape PRIVATE /MANIFEST:NO $<$<CONFIG:Release>:/LTCG /OPT:REF /OPT:ICF /INCREMENTAL:NO>)
target_link_libraries(Livescape PRIVATE 
  user32 gdi32 shell32 ole32 oleaut32 advapi32 comctl32 wtsapi32 dwmapi
  d3d11 dxgi dxguid dcomp d2d1 dwrite windowscodecs
  mfplat mfreadwrite mfuuid bcrypt version winhttp uiautomationcore delayimp)
# Only needed by the window, screen readers or updates, so do not load them for playback.
target_link_options(Livescape PRIVATE
  /DELAYLOAD:version.dll /DELAYLOAD:d2d1.dll /DELAYLOAD:dwrite.dll /DELAYLOAD:winhttp.dll /DELAYLOAD:uiautomationcore.dll)
