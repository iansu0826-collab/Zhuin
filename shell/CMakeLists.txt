cmake_minimum_required(VERSION 3.15)
project(zhuin_tip CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Static CRT: the IME is injected into arbitrary processes and must not require the VC++ Redistributable.
if(MSVC)
  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded")
endif()

add_library(zhuin_tip SHARED
  src/dllmain.cpp
  src/register.cpp
  src/text_service.cpp
  src/display_attr.cpp
  src/lang_bar.cpp
  src/settings.cpp
  src/candidate_window.cpp
  src/engine_host.cpp
  src/zhuin_tip.def)

target_include_directories(zhuin_tip PRIVATE include src)
target_compile_definitions(zhuin_tip PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(zhuin_tip PRIVATE ole32 oleaut32 uuid user32 gdi32 advapi32 shell32)

if(MSVC)
  target_compile_options(zhuin_tip PRIVATE /utf-8 /W4 /EHsc)
else()
  target_compile_options(zhuin_tip PRIVATE -Wall -Wextra)
  target_link_options(zhuin_tip PRIVATE -static -static-libgcc -static-libstdc++)
endif()
