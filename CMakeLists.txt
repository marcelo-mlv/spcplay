cmake_minimum_required(VERSION 3.16)
project(spcplay CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

# --- core: SPC emulator + player (no UI) ---------------------------------
add_library(spccore STATIC
  third_party/snes_spc/Snes_Spc.cpp
  third_party/snes_spc/Spc_Cpu.cpp
  third_party/snes_spc/Spc_Dsp.cpp
  third_party/snes_spc/Spc_Filter.cpp
  core/id666.cpp
  core/spc_player.cpp
  core/scope.cpp)
target_include_directories(spccore PUBLIC core third_party/snes_spc)
target_compile_definitions(spccore PRIVATE NDEBUG)

# --- Dear ImGui -----------------------------------------------------------
add_library(imgui STATIC
  third_party/imgui/imgui.cpp
  third_party/imgui/imgui_draw.cpp
  third_party/imgui/imgui_tables.cpp
  third_party/imgui/imgui_widgets.cpp
  third_party/imgui/backends/imgui_impl_sdl2.cpp
  third_party/imgui/backends/imgui_impl_sdlrenderer2.cpp)
target_include_directories(imgui PUBLIC third_party/imgui third_party/imgui/backends)

if(EMSCRIPTEN)
  set(SDL_FLAGS "-sUSE_SDL=2")
  target_compile_options(imgui PUBLIC ${SDL_FLAGS})
else()
  # Prefer SDL2's CMake package; fall back to pkg-config.
  find_package(SDL2 CONFIG QUIET)
  if(TARGET SDL2::SDL2)
    target_link_libraries(imgui PUBLIC SDL2::SDL2)
  else()
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(SDL2 REQUIRED IMPORTED_TARGET sdl2)
    target_link_libraries(imgui PUBLIC PkgConfig::SDL2)
  endif()
endif()

# --- app ------------------------------------------------------------------
set(APP_SOURCES app/main.cpp app/ui.cpp app/playlist.cpp app/exporter.cpp app/glyph_font.cpp)
if(EMSCRIPTEN)
  list(APPEND APP_SOURCES app/platform_web.cpp)
else()
  list(APPEND APP_SOURCES app/platform_native.cpp app/export_native.cpp)
endif()

add_executable(spcplay ${APP_SOURCES})
target_link_libraries(spcplay PRIVATE spccore imgui)

if(EMSCRIPTEN)
  set_target_properties(spcplay PROPERTIES OUTPUT_NAME "index" SUFFIX ".html")
  target_link_options(spcplay PRIVATE
    ${SDL_FLAGS}
    -sALLOW_MEMORY_GROWTH=1
    -sFETCH=1
    -sEXPORTED_FUNCTIONS=_main,_web_open_file,_malloc,_free
    -sEXPORTED_RUNTIME_METHODS=ccall,HEAPU8,UTF8ToString
    --shell-file ${CMAKE_SOURCE_DIR}/web/shell.html)
  set_property(TARGET spcplay APPEND PROPERTY LINK_DEPENDS ${CMAKE_SOURCE_DIR}/web/shell.html)
else()
  find_package(Threads REQUIRED)
  target_link_libraries(spcplay PRIVATE Threads::Threads)
  add_executable(spcplay-export tools/spc_export.cpp app/exporter.cpp app/export_native.cpp app/glyph_font.cpp)
  target_include_directories(spcplay-export PRIVATE app)
  target_link_libraries(spcplay-export PRIVATE spccore imgui Threads::Threads)
  add_executable(spc_render_test tools/spc_render_test.cpp)
  target_link_libraries(spc_render_test PRIVATE spccore)
  include(GNUInstallDirs)
  install(TARGETS spcplay spcplay-export RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
  install(FILES packaging/spcplay.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
endif()
