# Instalador (etapa 10, D-109): alvo naar_installer (build Release) e o que o
# teste integration.installer precisa. Sem o Inno Setup, só o alvo some; o
# teste se marca como pulado.

set(_naar_pf86_var "ProgramFiles(x86)")
set(_naar_pf86 "$ENV{${_naar_pf86_var}}")
find_program(NAAR_ISCC ISCC
  PATHS "$ENV{LOCALAPPDATA}/Programs/Inno Setup 6" "${_naar_pf86}/Inno Setup 6"
        "$ENV{ProgramFiles}/Inno Setup 6"
  NO_DEFAULT_PATH)

# As DLLs da CRT do Visual C++ vão ao lado do naar.exe (x64) e da ponte de 32
# bits (x86, copiadas pelo cmake/Bridge32.cmake).
include(NaarCrt)
naar_find_crt(x64 NAAR_CRT_DIR)
if(NOT NAAR_BRIDGE32)
  message(STATUS "Sem a ponte de 32 bits: sem o instalador")
  set(NAAR_ISCC "")
elseif(NOT NAAR_CRT_DIR OR NOT NAAR_CRT_X86_DIR)
  message(WARNING "CRT do Visual C++ não encontrada: sem o instalador")
  set(NAAR_ISCC "")
endif()

set(NAAR_INSTALLER_SCRIPT "${PROJECT_SOURCE_DIR}/installer/build_installer.cmake")
set(NAAR_VCPKG_SHARE "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/share")

if(NAAR_ISCC)
  add_custom_target(naar_installer
    COMMAND ${CMAKE_COMMAND} -DCONFIG=$<CONFIG> -DISCC=${NAAR_ISCC}
            -DBIN_DIR=$<TARGET_FILE_DIR:naar> -DCRT_DIR=${NAAR_CRT_DIR}
            -DVCPKG_SHARE=${NAAR_VCPKG_SHARE} -DVERSION=${PROJECT_VERSION}
            -DOUT_DIR=${CMAKE_BINARY_DIR}/installer -P ${NAAR_INSTALLER_SCRIPT}
    COMMENT "Instalador do NAAR (Inno Setup)"
    VERBATIM)
  add_dependencies(naar_installer naar naar-scan naar-plughost naar-ofxhost naar_lilv_dll)
else()
  message(STATUS "Inno Setup não encontrado: sem o alvo naar_installer")
endif()
