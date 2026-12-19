# Critério 1 da etapa 7: o arquivo flash+bip exportado tem desvio zero,
# medido pelo tools/check_sync.py (seção 15).
#
# Fonte: 10 s a 60 qps com um quadro branco e um bip a cada segundo. Exporta:
# - Master ProRes (sempre: o codificador é do FFmpeg);
# - Master ProRes a partir de 2,5 s (o intervalo desloca vídeo e áudio juntos);
# - Master ProRes a 30 qps (a regra do quadro N com as amostras de [N, N+1));
# - Web H.264, se a máquina tiver um codificador H.264 (NVENC, AMF, QSV ou o do
#   Media Foundation): desvio zero pelo FFmpeg e, pelo Media Foundation (o
#   player do Windows, que ignora a lista de edição do MP4), exatamente as
#   1024 amostras do atraso do codificador AAC (D-088).

file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")

function(run_checked what)
  execute_process(COMMAND ${ARGN} RESULT_VARIABLE rc TIMEOUT 600)
  if(NOT rc EQUAL 0)
    message(FATAL_ERROR "${what} terminou com ${rc}")
  endif()
endfunction()

run_checked("naar-gen-media video" "${GEN_EXE}" video "${WORK_DIR}/sync.mp4" --fps 60 --segundos 10)
run_checked("naar-gen-media projeto" "${GEN_EXE}" projeto "${WORK_DIR}/sync.mp4"
  "${WORK_DIR}/sync.naar")

# export(nome preset extensão código-esperado-ou-vazio opções...)
function(export_file name preset ext)
  execute_process(
    COMMAND "${NAAR_EXE}" --export "${WORK_DIR}/sync.naar" --preset ${preset}
      --out "${WORK_DIR}/${name}.${ext}" --tail 0 --report "${WORK_DIR}/${name}.json"
      --data-dir "${WORK_DIR}/dados" ${ARGN}
    RESULT_VARIABLE rc TIMEOUT 600)
  set(export_rc ${rc} PARENT_SCOPE)
endfunction()

function(check_sync file)
  run_checked("check_sync.py ${file}" "${PYTHON}" "${CHECK_SYNC}" "${WORK_DIR}/${file}"
    --gen "${GEN_EXE}" ${ARGN})
endfunction()

export_file(prores master-prores mov)
if(NOT export_rc EQUAL 0)
  message(FATAL_ERROR "exportação ProRes terminou com ${export_rc}")
endif()
check_sync(prores.mov)

export_file(prores_trecho master-prores mov --start 2.5 --end 8)
if(NOT export_rc EQUAL 0)
  message(FATAL_ERROR "exportação ProRes de 2,5 s a 8 s terminou com ${export_rc}")
endif()
check_sync(prores_trecho.mov)

export_file(prores_30 master-prores mov --fps 30)
if(NOT export_rc EQUAL 0)
  message(FATAL_ERROR "exportação ProRes a 30 qps terminou com ${export_rc}")
endif()
check_sync(prores_30.mov)

export_file(web web-h264 mp4)
if(export_rc EQUAL 6)
  message(STATUS "sem codificador H.264 nesta máquina: Web H.264 não conferido")
elseif(NOT export_rc EQUAL 0)
  message(FATAL_ERROR "exportação Web H.264 terminou com ${export_rc}")
else()
  file(READ "${WORK_DIR}/web.json" json)
  string(JSON encoder GET "${json}" video_encoder)
  message(STATUS "Web H.264 com ${encoder}")
  check_sync(web.mp4)
  execute_process(COMMAND "${GEN_EXE}" abrir-mf "${WORK_DIR}/web.mp4"
    RESULT_VARIABLE rc OUTPUT_QUIET TIMEOUT 300)
  if(rc EQUAL 3)
    message(STATUS "sem Media Foundation nesta máquina: leitura do Windows não conferida")
  else()
    check_sync(web.mp4 --leitor mf --esperado 1024)
  endif()
endif()
