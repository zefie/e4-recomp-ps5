# e4 - ReXGlue Recompiled Project
#
# The SDK package provides rexglue_project and the rexglue_setup_* functions.

cmake_minimum_required(VERSION 3.25)
project(e4 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if (REXSDK_DIR)
  add_subdirectory("${REXSDK_DIR}" rexglue-sdk)
else ()
  find_package(rexglue 0.16.1 REQUIRED CONFIG)
endif ()
rexglue_project(e4 OUTPUT_DIR generated/default)

# Host sources. src/main.cpp stays on the executable.
set(E4_HOST_SOURCES src/e4_hooks.cpp src/e4_online.cpp src/e4_online_linux.cpp src/e4_ps5_look.cpp src/e4_relay.cpp src/e4_versus.cpp src/e4_achievements.cpp src/e4_network.cpp src/e4_preset.cpp src/e4_songs.cpp src/e4_tempo.cpp)
set_source_files_properties(src/e4_ps5_look.cpp PROPERTIES COMPILE_DEFINITIONS "E4_ART=\"${CMAKE_CURRENT_SOURCE_DIR}/src/e4_art.bin\"" OBJECT_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/e4_art.bin)

# OBJECT and never STATIC, an archive drops the REX_EXPORT symbols.
add_library(e4_common OBJECT ${E4_HOST_SOURCES})
rexglue_setup_host_library(e4_common)

if (WIN32)
  add_executable(e4 WIN32 src/main.cpp)
else ()
  add_executable(e4 src/main.cpp)
endif ()

rexglue_setup_target(e4)
target_link_libraries(e4 PRIVATE e4_common)

# The online server's address, from .env (.env.example)
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/.env)
  file(STRINGS ${CMAKE_CURRENT_SOURCE_DIR}/.env E4_ENV REGEX "^E4_SERVER_(URL|NAME)=\"[^\"]+\"$")
  foreach(line IN LISTS E4_ENV)
    set_property(SOURCE src/e4_online.cpp src/e4_ps5_look.cpp APPEND PROPERTY COMPILE_DEFINITIONS "${line}")
  endforeach()
endif()
