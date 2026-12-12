# Critério 1 da etapa 2: audio32.naar (32 trilhas estéreo 48 kHz) toca com a
# carga do callback abaixo de 10% em bloco de 128, sem bloco atrasado nem
# falta de disco. Aqui as pistas têm 1 minuto (o bench completo usa 5 e é
# medido por tools/bench.ps1); a geração fica em MEDIA_DIR e só roda uma vez.
# A meta de carga vale para Release; em Debug só confere que tocou inteiro.

if(NOT EXISTS "${MEDIA_DIR}/audio32.naar")
  execute_process(COMMAND "${GEN_EXE}" bench "${MEDIA_DIR}" --minutos 1 --trilhas 32
    RESULT_VARIABLE rc OUTPUT_QUIET TIMEOUT 300)
  if(NOT rc EQUAL 0)
    message(FATAL_ERROR "naar-gen-media bench terminou com ${rc}")
  endif()
endif()

file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")
set(out "${WORK_DIR}/bench.json")
execute_process(
  COMMAND "${NAAR_EXE}" --bench "${MEDIA_DIR}/audio32.naar" --seconds 10 --block 128
    --out "${out}" --data-dir "${WORK_DIR}/dados"
  RESULT_VARIABLE rc TIMEOUT 60)
if(NOT rc EQUAL 0)
  message(FATAL_ERROR "naar.exe --bench terminou com ${rc}")
endif()

file(READ "${out}" json)
string(JSON tracks GET "${json}" tracks)
string(JSON blocks GET "${json}" callback_blocks)
string(JSON p50 GET "${json}" callback_load_p50_percent)
string(JSON p99 GET "${json}" callback_load_p99_percent)
string(JSON late GET "${json}" late_blocks)
string(JSON underruns GET "${json}" disk_underruns)
string(JSON nonfinite GET "${json}" nonfinite_blocks)
message(STATUS "${tracks} trilhas, ${blocks} blocos: carga p50 ${p50}%, p99 ${p99}%, "
               "${late} atrasados, ${underruns} faltas de disco")
if(NOT tracks EQUAL 32)
  message(FATAL_ERROR "o projeto abriu com ${tracks} trilhas")
endif()
if(blocks LESS 3500)  # 10 s a 48 kHz / 128 = 3750
  message(FATAL_ERROR "o callback rodou só ${blocks} blocos")
endif()
if(NOT underruns EQUAL 0 OR NOT nonfinite EQUAL 0)
  message(FATAL_ERROR "faltou disco (${underruns}) ou saiu NaN (${nonfinite})")
endif()
if(CONFIG STREQUAL "Release")
  if(p99 GREATER_EQUAL 10)
    message(FATAL_ERROR "carga p99 ${p99}% (meta < 10%)")
  endif()
  if(NOT late EQUAL 0)
    message(FATAL_ERROR "${late} blocos atrasados")
  endif()
endif()
