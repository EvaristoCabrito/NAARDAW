# Critério 2 da etapa 7: duas exportações seguidas de audio32.naar são
# idênticas bit a bit. Usa a mídia do integration.bench_audio32 (pistas de
# 1 minuto em MEDIA_DIR, geradas uma vez). Confere o WAV de 24 bits (o padrão)
# e o de 16 bits (com o dither TPDF, que usa uma semente fixa: D-087).

if(NOT EXISTS "${MEDIA_DIR}/audio32.naar")
  execute_process(COMMAND "${GEN_EXE}" bench "${MEDIA_DIR}" --minutos 1 --trilhas 32
    RESULT_VARIABLE rc OUTPUT_QUIET TIMEOUT 300)
  if(NOT rc EQUAL 0)
    message(FATAL_ERROR "naar-gen-media bench terminou com ${rc}")
  endif()
endif()

file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")

foreach(bits 24 16)
  set(hashes "")
  foreach(run 1 2)
    set(out "${WORK_DIR}/audio32_${bits}_${run}.wav")
    execute_process(
      COMMAND "${NAAR_EXE}" --export "${MEDIA_DIR}/audio32.naar" --preset wav --wav ${bits}
        --out "${out}" --report "${WORK_DIR}/audio32_${bits}_${run}.json"
        --data-dir "${WORK_DIR}/dados"
      RESULT_VARIABLE rc TIMEOUT 600)
    if(NOT rc EQUAL 0)
      message(FATAL_ERROR "exportação ${run} (${bits} bits) terminou com ${rc}")
    endif()
    file(SIZE "${out}" size)
    # 1 min + 2 s de cauda, estéreo, 48 kHz, mais o cabeçalho
    math(EXPR data "62 * 48000 * 2 * ${bits} / 8")
    math(EXPR header "${size} - ${data}")
    if(header LESS 44 OR header GREATER 4096)
      message(FATAL_ERROR "${out}: ${size} bytes (${data} de áudio esperados)")
    endif()
    file(SHA256 "${out}" hash)
    list(APPEND hashes ${hash})
  endforeach()
  list(GET hashes 0 first)
  list(GET hashes 1 second)
  message(STATUS "${bits} bits: ${first} / ${second}")
  if(NOT first STREQUAL second)
    message(FATAL_ERROR "as duas exportações de ${bits} bits diferem")
  endif()
endforeach()
