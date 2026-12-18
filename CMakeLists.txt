cmake_minimum_required(VERSION 3.20)
project(sysonify VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

find_package(Threads REQUIRED)
find_package(OpenGL REQUIRED)
cmake_policy(SET CMP0135 NEW)  # extracted files get extraction time, so edits to them rebuild
include(FetchContent)

# GLFW: Wayland always; X11 too when every header GLFW's X11 backend needs is installed
# (otherwise GLFW's configure would fail). Override with -DSYSONIFY_X11=ON/OFF.
find_package(X11 QUIET)
set(_x11_auto OFF)
if(X11_FOUND AND X11_Xrandr_INCLUDE_PATH AND X11_Xinerama_INCLUDE_PATH AND X11_Xkb_INCLUDE_PATH
   AND X11_Xcursor_INCLUDE_PATH AND X11_Xi_INCLUDE_PATH AND X11_Xshape_INCLUDE_PATH)
  set(_x11_auto ON)
endif()
option(SYSONIFY_X11 "Build GLFW's X11 backend (runs on X11 desktops)" ${_x11_auto})
message(STATUS "sysonify: X11 backend ${SYSONIFY_X11} (Wayland always on)")
set(GLFW_BUILD_X11 ${SYSONIFY_X11} CACHE BOOL "" FORCE)
set(GLFW_BUILD_WAYLAND ON CACHE BOOL "" FORCE)
set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_DOCS OFF CACHE BOOL "" FORCE)
set(GLFW_INSTALL OFF CACHE BOOL "" FORCE)
FetchContent_Declare(glfw URL https://github.com/glfw/glfw/archive/refs/tags/3.5.1.tar.gz)
FetchContent_Declare(imgui URL https://github.com/ocornut/imgui/archive/refs/tags/v1.93.1.tar.gz)
FetchContent_MakeAvailable(glfw imgui)

add_library(imgui STATIC
  ${imgui_SOURCE_DIR}/imgui.cpp
  ${imgui_SOURCE_DIR}/imgui_draw.cpp
  ${imgui_SOURCE_DIR}/imgui_tables.cpp
  ${imgui_SOURCE_DIR}/imgui_widgets.cpp
  ${imgui_SOURCE_DIR}/backends/imgui_impl_glfw.cpp
  ${imgui_SOURCE_DIR}/backends/imgui_impl_opengl3.cpp)
target_include_directories(imgui SYSTEM PUBLIC ${imgui_SOURCE_DIR} ${imgui_SOURCE_DIR}/backends)
target_link_libraries(imgui PUBLIC glfw OpenGL::GL)

add_library(miniaudio STATIC src/miniaudio_impl.c)
target_include_directories(miniaudio SYSTEM PUBLIC third_party)
target_link_libraries(miniaudio PUBLIC Threads::Threads ${CMAKE_DL_LIBS} m)

# Checks for sysonify's own code only; the fetched GLFW/ImGui and miniaudio build as usual.
set(SYSONIFY_SANITIZE "" CACHE STRING "Sanitizers for sysonify and its tests: empty, address,undefined, or thread")
option(SYSONIFY_WERROR "Treat warnings as errors in sysonify and its tests" OFF)
function(sysonify_checks target)
  target_compile_options(${target} PRIVATE -Wall -Wextra $<$<BOOL:${SYSONIFY_WERROR}>:-Werror>)
  if(SYSONIFY_SANITIZE)
    # no-recover: a UBSan finding fails the test instead of only printing
    target_compile_options(${target} PRIVATE -fsanitize=${SYSONIFY_SANITIZE} -fno-sanitize-recover=all -fno-omit-frame-pointer)
    target_link_options(${target} PRIVATE -fsanitize=${SYSONIFY_SANITIZE})
  endif()
endfunction()

add_executable(sysonify src/main.cpp)
sysonify_checks(sysonify)
target_compile_definitions(sysonify PRIVATE SYSONIFY_VERSION="${PROJECT_VERSION}"
                                            SYSONIFY_HAS_X11=$<BOOL:${SYSONIFY_X11}>)
target_link_libraries(sysonify PRIVATE miniaudio imgui)

# `cmake --install build` (default prefix /usr/local; use --prefix ~/.local for a per-user install):
# the binary, a launcher entry, the icon, a man page and AppStream metadata.
include(GNUInstallDirs)
configure_file(data/sysonify.1 ${CMAKE_CURRENT_BINARY_DIR}/sysonify.1 @ONLY)
install(TARGETS sysonify RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES data/sysonify.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
install(FILES data/sysonify.svg DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/sysonify.1 DESTINATION ${CMAKE_INSTALL_MANDIR}/man1)
install(FILES packaging/io.github.udaykiriti.sysonify.metainfo.xml DESTINATION ${CMAKE_INSTALL_DATADIR}/metainfo)

enable_testing()
foreach(t cpu_test ring_test psi_test mapping_test proctree_test events_test recording_test settings_test scope_test
          status_test capture_test concurrency_test parsers_fuzz_test render_bench
          oscillator_test osc_test hwmon_test replay_test)
  add_executable(${t} tests/${t}.cpp)
  target_include_directories(${t} PRIVATE src)
  sysonify_checks(${t})
  target_compile_options(${t} PRIVATE -UNDEBUG)  # keep asserts in release builds
  target_link_libraries(${t} PRIVATE Threads::Threads)
  add_test(NAME ${t} COMMAND ${t})
endforeach()
target_link_libraries(recording_test PRIVATE miniaudio)  # WAV export
target_link_libraries(parsers_fuzz_test PRIVATE miniaudio)  # recording.hpp
target_link_libraries(replay_test PRIVATE miniaudio)  # recording.hpp (kStepSeconds)
