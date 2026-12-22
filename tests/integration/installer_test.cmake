# Critério 1 da etapa 10 (D-109): o instalador fica abaixo de 40 MB, instala e
# desinstala sem deixar arquivos fora de %LOCALAPPDATA%\NAAR.
#
# Gera o instalador com o build Release (installer/build_installer.cmake),
# confere o tamanho e chama installer_check.ps1, que instala em modo
# silencioso, confere arquivos, atalho, associação do .naar, ícones e
# dependências, abre um projeto pelo comando da associação e desinstala.
# Pulado (NAAR_SKIP) fora do Release, sem o Inno Setup ou com o NAAR já
# instalado neste usuário (o teste não mexe numa instalação de verdade).

if(NOT CONFIG STREQUAL "Release")
  message(STATUS "NAAR_SKIP: o instalador leva o build Release")
  return()
endif()
if(NOT ISCC OR NOT EXISTS "${ISCC}")
  message(STATUS "NAAR_SKIP: Inno Setup (ISCC.exe) não encontrado")
  return()
endif()

file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")
set(OUT_DIR "${WORK_DIR}")
include("${INSTALLER_SCRIPT}")

set(setup "${WORK_DIR}/naar-${VERSION}-instalador.exe")
file(SIZE "${setup}" bytes)
math(EXPR limit "40 * 1024 * 1024")
if(NOT bytes LESS limit)
  message(FATAL_ERROR "instalador com ${bytes} bytes (meta < 40 MB)")
endif()

# Projeto com espaço e acento no nome: o comando da associação precisa das
# aspas.
set(project "${WORK_DIR}/teste associação.naar")
file(COPY_FILE "${EMPTY_PROJECT}" "${project}")

execute_process(
  COMMAND "${POWERSHELL}" -NoProfile -ExecutionPolicy Bypass -File "${CHECK_SCRIPT}"
    -Setup "${setup}" -Work "${WORK_DIR}" -Project "${project}"
  RESULT_VARIABLE rc
  OUTPUT_VARIABLE out
  ERROR_VARIABLE out
  TIMEOUT 600)
message("${out}")
if(NOT rc EQUAL 0)
  message(FATAL_ERROR "installer_check.ps1 terminou com ${rc}")
endif()
