# Triplet da ponte de 32 bits (etapa 9, overlay): o naar-plughost32.exe e o
# naar-scan32.exe. As mesmas regras do x64-windows-static-md: bibliotecas
# estáticas, CRT dinâmica e o compilador do MSVC 2022 (v143, 14.44).
set(VCPKG_TARGET_ARCHITECTURE x86)
set(VCPKG_CRT_LINKAGE dynamic)
set(VCPKG_LIBRARY_LINKAGE static)
set(VCPKG_PLATFORM_TOOLSET v143)
set(VCPKG_PLATFORM_TOOLSET_VERSION 14.44)
