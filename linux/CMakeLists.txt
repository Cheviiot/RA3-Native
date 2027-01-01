cmake_minimum_required(VERSION 3.20)
project(ra3native_linux CXX C)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(RT_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../runtime)

set(LIFTED_DIR "" CACHE PATH "Directory with lifted_*.cpp, lifted_table.cpp, lifted_decl.h")
set(RA3_LIFTED_OPT "-O1" CACHE STRING "Optimisation flag for the generated lifted sources (-O1 for bring-up, -O2 for release)")
set(RA3_CCACHE ON CACHE BOOL "Use ccache when available")
set(RA3_LINKER "lld" CACHE STRING "Linker to use (lld, gold or empty for the default)")

if(NOT LIFTED_DIR)
  message(FATAL_ERROR "LIFTED_DIR is required: run the lifter first (see linux/dev.py or .github/workflows/android.yml)")
endif()
file(GLOB LIFTED_SRC ${LIFTED_DIR}/lifted_*.cpp)
list(LENGTH LIFTED_SRC LIFTED_COUNT)
if(LIFTED_COUNT LESS 2)
  message(FATAL_ERROR "No lifted_*.cpp in ${LIFTED_DIR}")
endif()
message(STATUS "Lifted sources: ${LIFTED_COUNT} files in ${LIFTED_DIR} (${RA3_LIFTED_OPT})")

find_package(PkgConfig REQUIRED)
pkg_check_modules(SDL2 REQUIRED IMPORTED_TARGET sdl2)
pkg_check_modules(EGL REQUIRED IMPORTED_TARGET egl)
pkg_check_modules(GLES REQUIRED IMPORTED_TARGET glesv2)
find_package(Threads REQUIRED)
find_package(OpenGL REQUIRED)

if(RA3_CCACHE)
  find_program(CCACHE_PROGRAM ccache)
  if(CCACHE_PROGRAM)
    set(CMAKE_CXX_COMPILER_LAUNCHER ${CCACHE_PROGRAM})
    message(STATUS "Using ccache: ${CCACHE_PROGRAM}")
  endif()
endif()

set(RT_SRC
  ${RT_DIR}/guest.cpp
  ${RT_DIR}/imports.cpp
  ${RT_DIR}/pe_loader.cpp
  ${RT_DIR}/heap.cpp
  ${RT_DIR}/rt.cpp
  ${RT_DIR}/fmt.cpp
  ${RT_DIR}/crt.cpp
  ${RT_DIR}/msvcp80.cpp
  ${RT_DIR}/steam.cpp
  ${RT_DIR}/kernel32.cpp
  ${RT_DIR}/misc.cpp
  ${RT_DIR}/input.cpp
  ${RT_DIR}/cursor.cpp
  ${RT_DIR}/hud.cpp
  ${RT_DIR}/ws2.cpp
  ${RT_DIR}/dsound.cpp
  ${RT_DIR}/d3d9.cpp
  ${RT_DIR}/d3d9_dev.cpp
  ${RT_DIR}/d3d9_fx.cpp
  ${RT_DIR}/d3d9_gl.cpp
  ${RT_DIR}/d3d9_ui.cpp
  ${RT_DIR}/d3d9_tex.cpp
  ${RT_DIR}/glrec.cpp
  ${RT_DIR}/gputime.cpp
  ${RT_DIR}/perfhint.cpp
  ${RT_DIR}/gfx_sdl.cpp
  ${RT_DIR}/launch.cpp
  ${RT_DIR}/prof.cpp
  ${RT_DIR}/etc2.cpp
  ${RT_DIR}/third_party/etcpak/ProcessRGB.cpp
  ${RT_DIR}/third_party/etcpak/Tables.cpp
  ${RT_DIR}/third_party/etcpak/Dither.cpp
)

add_library(ra3rt STATIC ${RT_SRC})
target_include_directories(ra3rt PUBLIC ${RT_DIR})
target_compile_definitions(ra3rt PUBLIC RA3_LINUX=1)
target_compile_options(ra3rt PRIVATE -O2 -g0 -fno-strict-aliasing -w -pipe)
target_link_libraries(ra3rt PUBLIC PkgConfig::SDL2 PkgConfig::EGL PkgConfig::GLES Threads::Threads ${CMAKE_DL_LIBS} m)

add_executable(ra3native113
  ${CMAKE_CURRENT_SOURCE_DIR}/linux_main.cpp
  ${LIFTED_SRC}
)
target_include_directories(ra3native113 PRIVATE ${LIFTED_DIR} ${RT_DIR})
target_compile_definitions(ra3native113 PRIVATE RA3_GAME_113=1 RA3_LINUX=1)
target_compile_options(ra3native113 PRIVATE ${RA3_LIFTED_OPT} -g0 -fno-strict-aliasing -w -pipe)
if(RA3_LINKER)
  target_link_options(ra3native113 PRIVATE -fuse-ld=${RA3_LINKER})
endif()
target_link_libraries(ra3native113 PRIVATE -Wl,--whole-archive ra3rt -Wl,--no-whole-archive)
