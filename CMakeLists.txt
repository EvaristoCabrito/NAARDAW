cmake_minimum_required(VERSION 3.25)

option(NAAR_PROFILE "Compila a medição com Tracy" OFF)
option(NAAR_BUILD_TESTS "Compila os testes" ON)

# A feature "profile" do vcpkg.json só é instalada quando NAAR_PROFILE=ON.
if(NAAR_PROFILE)
  list(APPEND VCPKG_MANIFEST_FEATURES "profile")
endif()

project(naar VERSION 0.1.0 DESCRIPTION "DAW e editor de vídeo" LANGUAGES CXX)

if(NOT MSVC)
  message(FATAL_ERROR "A etapa atual só compila com MSVC 2022 (seção 2 da espec).")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(NaarTargets)

find_package(imgui CONFIG REQUIRED)
find_package(yyjson CONFIG REQUIRED)
find_package(clap CONFIG REQUIRED)
find_package(unofficial-openfx CONFIG REQUIRED)
# FFmpeg (LGPL, DLLs; D-032): FindFFMPEG do wrapper do vcpkg.
find_package(FFMPEG REQUIRED)
include(Vst3Sdk)
if(NAAR_PROFILE)
  find_package(Tracy CONFIG REQUIRED)
endif()

add_subdirectory(src)
add_subdirectory(tools)

if(NAAR_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
