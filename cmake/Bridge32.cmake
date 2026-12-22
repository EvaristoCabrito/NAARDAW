# Ponte de 32 bits (etapa 9, D-107): um segundo build do mesmo código, x86,
# com NAAR_BRIDGE_ONLY. Ele faz o naar-scan32.exe e o naar-plughost32.exe,
# copiados para a pasta do naar.exe, e os plugins de teste de 32 bits em
# ${NAAR_BRIDGE32_DIR}/tests/plugins. As dependências x86 do vcpkg ficam numa
# pasta própria: o modo manifesto apaga do "installed" o que não pediu.

if(NOT CMAKE_GENERATOR MATCHES "^Visual Studio")
  message(FATAL_ERROR "A ponte de 32 bits precisa do gerador do Visual Studio "
                      "(ou -DNAAR_BRIDGE32=OFF)")
endif()

include(ExternalProject)

set(NAAR_BRIDGE32_DIR "${CMAKE_BINARY_DIR}/x86" CACHE INTERNAL "")

set(_bridge_args
  -DCMAKE_TOOLCHAIN_FILE=${CMAKE_TOOLCHAIN_FILE}
  -DVCPKG_TARGET_TRIPLET=x86-windows-static-md
  -DNAAR_BRIDGE_ONLY=ON
  -DNAAR_BRIDGE32=OFF)
if(DEFINED VCPKG_INSTALLED_DIR)
  list(APPEND _bridge_args -DVCPKG_INSTALLED_DIR=${VCPKG_INSTALLED_DIR}-x86)
endif()
if(VCPKG_INSTALL_OPTIONS)
  # Lista do CMake: "|" vira ";" na linha de comando (LIST_SEPARATOR).
  string(REPLACE ";" "|" _options "${VCPKG_INSTALL_OPTIONS}")
  list(APPEND _bridge_args -DVCPKG_INSTALL_OPTIONS=${_options})
endif()
if(CMAKE_GENERATOR_INSTANCE)
  list(APPEND _bridge_args -DCMAKE_GENERATOR_INSTANCE=${CMAKE_GENERATOR_INSTANCE})
endif()

ExternalProject_Add(naar_bridge32
  SOURCE_DIR "${CMAKE_SOURCE_DIR}"
  BINARY_DIR "${NAAR_BRIDGE32_DIR}"
  CMAKE_GENERATOR "${CMAKE_GENERATOR}"
  CMAKE_GENERATOR_PLATFORM Win32
  CMAKE_GENERATOR_TOOLSET "${CMAKE_GENERATOR_TOOLSET}"
  CMAKE_ARGS ${_bridge_args}
  LIST_SEPARATOR "|"
  BUILD_COMMAND ${CMAKE_COMMAND} --build <BINARY_DIR> --config $<CONFIG>
                --target naar_bridge naar_test_plugins
  INSTALL_COMMAND ""
  BUILD_ALWAYS ON
  STEP_TARGETS build)

# Ao lado do naar-plughost.exe e do naar-scan.exe (a pasta do naar.exe).
ExternalProject_Add_Step(naar_bridge32 copy
  COMMAND ${CMAKE_COMMAND} -E copy_if_different
          "${NAAR_BRIDGE32_DIR}/src/$<CONFIG>/naar-scan32.exe"
          "${NAAR_BRIDGE32_DIR}/src/$<CONFIG>/naar-plughost32.exe"
          "$<TARGET_FILE_DIR:naar-plughost>"
  DEPENDEES build
  ALWAYS ON)
