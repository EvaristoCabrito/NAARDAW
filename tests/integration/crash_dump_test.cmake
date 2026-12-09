# naar.exe --test-crash provoca uma falha de acesso à memória: o processo
# precisa terminar com erro e deixar um minidump em <dados>/crashes.

file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")

execute_process(
  COMMAND "${NAAR_EXE}" --test-crash --data-dir "${WORK_DIR}"
  RESULT_VARIABLE rc
  TIMEOUT 60)
if(rc EQUAL 0)
  message(FATAL_ERROR "naar.exe --test-crash terminou sem erro")
endif()

file(GLOB dumps "${WORK_DIR}/crashes/*.dmp")
list(LENGTH dumps count)
if(count EQUAL 0)
  message(FATAL_ERROR "nenhum minidump em ${WORK_DIR}/crashes")
endif()
list(GET dumps 0 dump)
file(SIZE "${dump}" size)
message(STATUS "Minidump gravado: ${dump} (${size} bytes)")
if(size LESS 1024)
  message(FATAL_ERROR "minidump pequeno demais")
endif()
