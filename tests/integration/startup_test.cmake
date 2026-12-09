# Abre o naar.exe com --measure-startup: a janela precisa desenhar o primeiro
# quadro, gravar a medição e fechar sozinha com código 0.
# A meta de tempo (< 0,3 s) é conferida por tools/bench.ps1.

file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")
set(out "${WORK_DIR}/startup.json")

execute_process(
  COMMAND "${NAAR_EXE}" --measure-startup --out "${out}" --data-dir "${WORK_DIR}/dados"
  RESULT_VARIABLE rc
  TIMEOUT 30)
if(NOT rc EQUAL 0)
  message(FATAL_ERROR "naar.exe --measure-startup terminou com ${rc}")
endif()
if(NOT EXISTS "${out}")
  message(FATAL_ERROR "medição não gravada em ${out}")
endif()

file(READ "${out}" json)
string(JSON startup GET "${json}" startup_ms)
string(JSON workingSet GET "${json}" working_set_mb)
message(STATUS "Primeiro quadro em ${startup} ms; RAM ${workingSet} MB")
if(startup LESS_EQUAL 0)
  message(FATAL_ERROR "startup_ms inválido: ${startup}")
endif()

if(NOT EXISTS "${WORK_DIR}/dados/logs/naar.log")
  message(FATAL_ERROR "log não criado")
endif()
file(READ "${WORK_DIR}/dados/logs/naar.log" logText)
if(NOT logText MATCHES "Primeiro quadro desenhado")
  message(FATAL_ERROR "log sem o registro do primeiro quadro")
endif()
