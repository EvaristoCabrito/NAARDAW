# Alvos importados do VST3 SDK v3.8.1 instalado pelo vcpkg (o port não traz
# configuração CMake). O host usa só pluginterfaces, base, sdk_common e
# sdk_hosting (seção 2). A biblioteca "sdk" (classes base de plugin) serve só
# aos plugins de teste em tests/plugins.

set(_vst3_prefix "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}")
if(NOT EXISTS "${_vst3_prefix}/include/vst3sdk/pluginterfaces/base/funknown.h")
  message(FATAL_ERROR "VST3 SDK não encontrado em ${_vst3_prefix} (vcpkg install falhou?)")
endif()

function(_naar_vst3_import name)
  add_library(vst3::${name} STATIC IMPORTED GLOBAL)
  set_target_properties(vst3::${name} PROPERTIES
    IMPORTED_CONFIGURATIONS "DEBUG;RELEASE"
    IMPORTED_LOCATION_RELEASE "${_vst3_prefix}/lib/vst3sdk/${name}.lib"
    IMPORTED_LOCATION_DEBUG "${_vst3_prefix}/debug/lib/vst3sdk/${name}.lib"
    MAP_IMPORTED_CONFIG_RELWITHDEBINFO RELEASE
    MAP_IMPORTED_CONFIG_MINSIZEREL RELEASE
    INTERFACE_INCLUDE_DIRECTORIES "${_vst3_prefix}/include/vst3sdk")
  if(ARGN)
    set_target_properties(vst3::${name} PROPERTIES INTERFACE_LINK_LIBRARIES "${ARGN}")
  endif()
endfunction()

_naar_vst3_import(pluginterfaces)
_naar_vst3_import(base vst3::pluginterfaces)
_naar_vst3_import(sdk_common vst3::base)
_naar_vst3_import(sdk_hosting vst3::sdk_common)
_naar_vst3_import(sdk vst3::sdk_common)

# Fontes do SDK compilados junto com quem usa (instalados pelo port overlay).
set(_vst3_src "${_vst3_prefix}/include/vst3sdk")
set(NAAR_VST3_HOSTING_SOURCES
  "${_vst3_src}/public.sdk/source/vst/hosting/module_win32.cpp"
  "${_vst3_src}/public.sdk/source/vst/hosting/plugprovider.cpp"
  "${_vst3_src}/public.sdk/source/common/memorystream.cpp"
  CACHE INTERNAL "")
set(NAAR_VST3_PLUGIN_MAIN_SOURCES
  "${_vst3_src}/public.sdk/source/main/dllmain.cpp"
  CACHE INTERNAL "")

# Ferramenta do SDK que gera Contents/Resources/moduleinfo.json.
set(NAAR_VST3_MODULEINFOTOOL "${_vst3_prefix}/tools/vst3sdk/moduleinfotool.exe" CACHE INTERNAL "")
