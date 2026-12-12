# Triplet do NAAR (overlay): bibliotecas estáticas, CRT dinâmica, e sempre o
# compilador do MSVC 2022 (toolset v143, 14.44), mesmo numa máquina que só
# tenha o Visual Studio 2026 com o componente do MSVC 14.44 (seção 2).
set(VCPKG_TARGET_ARCHITECTURE x64)
set(VCPKG_CRT_LINKAGE dynamic)
set(VCPKG_LIBRARY_LINKAGE static)
set(VCPKG_PLATFORM_TOOLSET v143)
set(VCPKG_PLATFORM_TOOLSET_VERSION 14.44)

# FFmpeg (LGPL 2.1) sempre em DLL, nunca estático (seção 2).
if(PORT STREQUAL "ffmpeg")
  set(VCPKG_LIBRARY_LINKAGE dynamic)
endif()
