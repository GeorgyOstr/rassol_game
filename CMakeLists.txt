cmake_minimum_required(VERSION 3.16)
project(rassol CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

# Release builds link SDL2 and the C++ runtime statically so the game is a single
# file that runs without SDL2 installed. Needs a static SDL2 built with its default
# dynamic loading of X11/Wayland/audio backends (see .github/workflows/release.yml).
option(RASSOL_STATIC "Link SDL2 and the C++ runtime statically" OFF)

find_package(SDL2 REQUIRED)
add_executable(rassol WIN32 src/main.cpp)  # WIN32: no console window on Windows
if(TARGET SDL2::SDL2main)
  target_link_libraries(rassol PRIVATE SDL2::SDL2main)
endif()
if(RASSOL_STATIC)
  target_link_libraries(rassol PRIVATE SDL2::SDL2-static)
  target_link_options(rassol PRIVATE -static-libgcc -static-libstdc++)
  if(WIN32)
    target_link_options(rassol PRIVATE -static)
  endif()
else()
  target_link_libraries(rassol PRIVATE SDL2::SDL2)
endif()
target_compile_options(rassol PRIVATE -Wall -Wextra -O2)
