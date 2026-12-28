cmake_minimum_required(VERSION 3.15)
project(zhuin_tip CXX RC)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Static CRT: the IME is injected into arbitrary processes and must not require the VC++ Redistributable.
if(MSVC)
  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded")
endif()

add_library(zhuin_tip SHARED
  src/dllmain.cpp
  src/register.cpp
  src/uninstall_clean.cpp
  src/text_service.cpp
  src/display_attr.cpp
  src/lang_bar.cpp
  src/settings.cpp
  src/theme.cpp
  src/candidate_window.cpp
  src/engine_host.cpp
  src/ui_element.cpp
  src/zhuin.rc
  src/zhuin_tip.def)

target_include_directories(zhuin_tip PRIVATE include src)
target_compile_definitions(zhuin_tip PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(zhuin_tip PRIVATE ole32 oleaut32 uuid user32 gdi32 advapi32 shell32 userenv)

if(MSVC)
  target_compile_options(zhuin_tip PRIVATE /utf-8 /W4 /EHsc)
else()
  target_compile_options(zhuin_tip PRIVATE -Wall -Wextra)
  target_link_options(zhuin_tip PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# Preview tool (CI only, not installed): renders the candidate window into PNG files.
add_executable(zhuin_candidate_preview tools/candidate_preview.cpp src/theme.cpp src/candidate_window.cpp src/settings_ui.cpp src/tour_ui.cpp src/ui_theme.cpp src/help.cpp src/settings.cpp src/update_core.cpp)
target_include_directories(zhuin_candidate_preview PRIVATE src)
target_compile_definitions(zhuin_candidate_preview PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX ZHUIN_PREVIEW)
target_link_libraries(zhuin_candidate_preview PRIVATE user32 gdi32 ole32 advapi32 shell32 windowscodecs d2d1 userenv bcrypt version)
if(MSVC)
  target_compile_options(zhuin_candidate_preview PRIVATE /utf-8 /W4 /EHsc)
else()
  target_link_options(zhuin_candidate_preview PRIVATE -municode)
endif()

# Settings program (x64 build is installed once; both TIP DLLs launch it).
add_executable(zhuin_settings WIN32 src/settings_app.cpp src/uninstall_clean.cpp src/settings_ui.cpp src/tour_ui.cpp src/ui_theme.cpp src/xray_window.cpp src/help.cpp src/theme.cpp src/candidate_window.cpp src/settings.cpp src/update_core.cpp src/zhuin.rc src/zhuin_settings.manifest)
target_include_directories(zhuin_settings PRIVATE include src)
target_compile_definitions(zhuin_settings PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(zhuin_settings PRIVATE comctl32 comdlg32 user32 gdi32 shell32 ole32 advapi32 msi rstrtmgr userenv bcrypt version)
if(MSVC)
  target_compile_options(zhuin_settings PRIVATE /utf-8 /W4 /EHsc)
  target_link_options(zhuin_settings PRIVATE /ENTRY:wWinMainCRTStartup)
endif()

# Custom touchscreen floating keyboard (x64 build is installed once; follows IME theme).
add_executable(zhuin_keyboard WIN32 src/keyboard_app.cpp src/keyboard_window.cpp src/keyboard_layout.cpp src/theme.cpp src/settings.cpp src/zhuin.rc)
target_include_directories(zhuin_keyboard PRIVATE include src)
target_compile_definitions(zhuin_keyboard PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(zhuin_keyboard PRIVATE user32 gdi32 shell32 ole32 advapi32 userenv)
if(MSVC)
  target_compile_options(zhuin_keyboard PRIVATE /utf-8 /W4 /EHsc)
  target_link_options(zhuin_keyboard PRIVATE /ENTRY:wWinMainCRTStartup)
endif()

# Online updates (x64 build, installed once): the only program that goes online; see src/update_core.h.
add_executable(zhuin_update WIN32 src/update_app.cpp src/update_net.cpp src/update_core.cpp src/zhuin.rc)
set(ZHUIN_UPDATE_LIBS bcrypt version shell32 ole32 oleaut32 advapi32 user32 comsuppw taskschd)
# The same with another server, key and folders taken from the environment, for tests. Never installed.
add_executable(zhuin_update_test WIN32 EXCLUDE_FROM_ALL src/update_app.cpp src/update_net.cpp src/update_core.cpp src/zhuin.rc)
target_compile_definitions(zhuin_update_test PRIVATE ZHUIN_UPDATE_TEST)
add_executable(zhuin_update_tests tests/update_tests.cpp src/update_core.cpp)  # unit tests
target_compile_definitions(zhuin_update_tests PRIVATE ZHUIN_UPDATE_TEST)
add_executable(zhuin_uninstall_tests tests/uninstall_tests.cpp src/uninstall_clean.cpp)
target_include_directories(zhuin_uninstall_tests PRIVATE src)
target_compile_definitions(zhuin_uninstall_tests PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(zhuin_uninstall_tests PRIVATE user32 advapi32 shell32 ole32)
if(MSVC)
  target_compile_options(zhuin_uninstall_tests PRIVATE /utf-8 /W4 /EHsc)
endif()
foreach(t zhuin_update zhuin_update_test zhuin_update_tests)
  target_include_directories(${t} PRIVATE src)
  target_compile_definitions(${t} PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
  target_link_libraries(${t} PRIVATE ${ZHUIN_UPDATE_LIBS})
  if(MSVC)
    target_compile_options(${t} PRIVATE /utf-8 /W4 /EHsc)
  endif()
endforeach()
foreach(t zhuin_update zhuin_update_test)
  target_link_libraries(${t} PRIVATE winhttp)
  if(MSVC)
    target_link_options(${t} PRIVATE /ENTRY:wWinMainCRTStartup)
  endif()
endforeach()
