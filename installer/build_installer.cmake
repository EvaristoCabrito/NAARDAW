# Gera o instalador do NAAR (etapa 10, D-109) com o Inno Setup.
#
#   cmake -DISCC=<ISCC.exe> -DBIN_DIR=<pasta do naar.exe, Release>
#         -DCRT_DIR=<Microsoft.VC143.CRT x64> -DVCPKG_SHARE=<installed/<triplet>/share>
#         -DVERSION=1.0.0 -DOUT_DIR=<saída> -P installer/build_installer.cmake
#
# Junta as licenças das bibliotecas do vcpkg (share/<porta>/copyright, menos as
# ferramentas de build vcpkg-*) em OUT_DIR/licencas e chama o ISCC com o
# installer/naar.iss. Usado pelo alvo naar_installer e pelo teste
# integration.installer.

foreach(var ISCC BIN_DIR CRT_DIR VCPKG_SHARE VERSION OUT_DIR)
  if(NOT DEFINED ${var} OR "${${var}}" STREQUAL "")
    message(FATAL_ERROR "build_installer.cmake: falta -D${var}")
  endif()
endforeach()
if(DEFINED CONFIG AND NOT CONFIG STREQUAL "Release")
  message(FATAL_ERROR "o instalador leva o build Release (foi ${CONFIG})")
endif()
get_filename_component(root "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)

set(licenses "${OUT_DIR}/licencas")
file(REMOVE_RECURSE "${licenses}")
file(MAKE_DIRECTORY "${licenses}")
file(GLOB ports LIST_DIRECTORIES true "${VCPKG_SHARE}/*")
set(count 0)
foreach(port IN LISTS ports)
  get_filename_component(name "${port}" NAME)
  if(name MATCHES "^vcpkg-" OR NOT EXISTS "${port}/copyright")
    continue()
  endif()
  file(COPY_FILE "${port}/copyright" "${licenses}/${name}.txt")
  math(EXPR count "${count} + 1")
endforeach()
if(count EQUAL 0)
  message(FATAL_ERROR "nenhuma licença em ${VCPKG_SHARE}")
endif()

execute_process(
  COMMAND "${ISCC}" /Qp
    "/DVersion=${VERSION}"
    "/DSourceDir=${BIN_DIR}"
    "/DCrtDir=${CRT_DIR}"
    "/DLicenseDir=${licenses}"
    "/DManualFile=${root}/docs/MANUAL.md"
    "/DIconDir=${root}/src/app"
    "/O${OUT_DIR}"
    "${root}/installer/naar.iss"
  RESULT_VARIABLE rc
  OUTPUT_VARIABLE out
  ERROR_VARIABLE out)
if(NOT rc EQUAL 0)
  message(FATAL_ERROR "ISCC terminou com ${rc}:\n${out}")
endif()
set(setup "${OUT_DIR}/naar-${VERSION}-instalador.exe")
if(NOT EXISTS "${setup}")
  message(FATAL_ERROR "o ISCC não gerou ${setup}")
endif()
file(SIZE "${setup}" bytes)
message(STATUS "Instalador: ${setup} (${bytes} bytes, ${count} licenças)")
