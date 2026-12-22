# Pasta das DLLs da CRT do Visual C++ (Microsoft.VC14x.CRT) para uma
# arquitetura (x64 ou x86), que vão ao lado dos executáveis (D-109, D-111).
#
# Primeiro a do compilador em uso (InstallRequiredSystemLibraries); se não
# achar, a mais nova em <VS>/VC/Redist/MSVC: as DLLs têm os mesmos nomes desde
# o VS 2015 e a mais nova roda o que as anteriores compilaram (o runner do CI
# tem o VS 2026 com o MSVC 14.44). Vazio se não houver nenhuma.

set(_naar_crt_names msvcp140.dll msvcp140_atomic_wait.dll vcruntime140.dll)

function(_naar_crt_complete dir arch out)
  set(names ${_naar_crt_names})
  if(arch STREQUAL "x64")
    list(APPEND names vcruntime140_1.dll)
  endif()
  foreach(n IN LISTS names)
    if(NOT EXISTS "${dir}/${n}")
      set(${out} FALSE PARENT_SCOPE)
      return()
    endif()
  endforeach()
  set(${out} TRUE PARENT_SCOPE)
endfunction()

function(naar_find_crt arch out)
  set(CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS_SKIP TRUE)
  include(InstallRequiredSystemLibraries)
  foreach(dll IN LISTS CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS)
    if(dll MATCHES "/vcruntime140\\.dll$")
      get_filename_component(dir "${dll}" DIRECTORY)
      string(REGEX REPLACE "/x64/" "/${arch}/" dir "${dir}")
      _naar_crt_complete("${dir}" ${arch} ok)
      if(ok)
        set(${out} "${dir}" PARENT_SCOPE)
        return()
      endif()
    endif()
  endforeach()
  if(CMAKE_GENERATOR_INSTANCE)
    file(GLOB dirs LIST_DIRECTORIES true
      "${CMAKE_GENERATOR_INSTANCE}/VC/Redist/MSVC/*/${arch}/Microsoft.VC14*.CRT")
    list(SORT dirs COMPARE NATURAL ORDER DESCENDING)
    foreach(dir IN LISTS dirs)
      _naar_crt_complete("${dir}" ${arch} ok)
      if(ok)
        set(${out} "${dir}" PARENT_SCOPE)
        return()
      endif()
    endforeach()
  endif()
  set(${out} "" PARENT_SCOPE)
endfunction()
