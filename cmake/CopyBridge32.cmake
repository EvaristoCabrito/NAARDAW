# Copia a ponte de 32 bits para a subpasta x86 da pasta do naar.exe (D-111):
# o naar-scan32.exe, o naar-plughost32.exe e, fora do Debug, as DLLs x86 da
# CRT do Visual C++. Chamado por cmake/Bridge32.cmake com -DCONFIG, -DSRC,
# -DDEST e -DCRT (caminhos separados por "*").

file(MAKE_DIRECTORY "${DEST}")
file(COPY_FILE "${SRC}/naar-scan32.exe" "${DEST}/naar-scan32.exe" ONLY_IF_DIFFERENT)
file(COPY_FILE "${SRC}/naar-plughost32.exe" "${DEST}/naar-plughost32.exe" ONLY_IF_DIFFERENT)
if(NOT CONFIG STREQUAL "Debug")
  string(REPLACE "*" ";" crt "${CRT}")
  foreach(dll IN LISTS crt)
    get_filename_component(name "${dll}" NAME)
    file(COPY_FILE "${dll}" "${DEST}/${name}" ONLY_IF_DIFFERENT)
  endforeach()
endif()
