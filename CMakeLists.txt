cmake_minimum_required(VERSION 3.25)

option(NAAR_PROFILE "Compila a medição com Tracy" OFF)
option(NAAR_BUILD_TESTS "Compila os testes" ON)
# Ponte de 32 bits (etapa 9, D-107). NAAR_BRIDGE32: o build principal (x64)
# chama um segundo build, x86, com NAAR_BRIDGE_ONLY: só o naar-scan32.exe, o
# naar-plughost32.exe e os plugins de teste de 32 bits.
option(NAAR_BRIDGE32 "Compila a ponte de 32 bits junto (build x86 separado)" ON)
option(NAAR_BRIDGE_ONLY "Só a ponte de 32 bits (o build x86 que o principal chama)" OFF)

# A feature "profile" do vcpkg.json só é instalada quando NAAR_PROFILE=ON. A
# ponte de 32 bits não leva a feature "app" (imgui, FFmpeg, doctest).
if(NAAR_PROFILE)
  list(APPEND VCPKG_MANIFEST_FEATURES "profile")
endif()
if(NAAR_BRIDGE_ONLY)
  set(VCPKG_MANIFEST_NO_DEFAULT_FEATURES ON)
endif()

project(naar VERSION 1.0.0 DESCRIPTION "DAW e editor de vídeo" LANGUAGES CXX)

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

find_package(yyjson CONFIG REQUIRED)
find_package(clap CONFIG REQUIRED)
find_package(unofficial-openfx CONFIG REQUIRED)
include(Vst3Sdk)
if(NAAR_PROFILE)
  find_package(Tracy CONFIG REQUIRED)
endif()

if(NAAR_BRIDGE_ONLY)
  if(NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
    message(FATAL_ERROR "NAAR_BRIDGE_ONLY é o build de 32 bits (-A Win32)")
  endif()
  add_subdirectory(src)
  add_subdirectory(tests/plugins)
  return()
endif()

find_package(imgui CONFIG REQUIRED)
# FFmpeg (LGPL, DLLs; D-032): FindFFMPEG do wrapper do vcpkg.
find_package(FFMPEG REQUIRED)
if(NAAR_BRIDGE32)
  include(Bridge32)
endif()

add_subdirectory(src)
add_subdirectory(tools)
include(NaarInstaller)

if(NAAR_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
