# Critério 3 da etapa 7: export.naar (2 min de vídeo 1080p60 e áudio, seção
# 12) exporta em Web H.264 a 3x o tempo real ou mais com NVENC.
#
# Primeiro exporta 2 s do vídeo de sincronia para saber o codificador da
# máquina: sem NVENC (o runner do CI não tem GPU) o critério não se aplica e o
# teste é pulado. A meta vale para Release; em Debug exporta 10 s e só confere
# que terminou.

file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")

execute_process(COMMAND "${GEN_EXE}" video "${WORK_DIR}/curto.mp4" --fps 60 --segundos 2
  RESULT_VARIABLE rc OUTPUT_QUIET TIMEOUT 120)
if(rc EQUAL 0)
  execute_process(COMMAND "${GEN_EXE}" projeto "${WORK_DIR}/curto.mp4" "${WORK_DIR}/curto.naar"
    RESULT_VARIABLE rc TIMEOUT 60)
endif()
if(NOT rc EQUAL 0)
  message(FATAL_ERROR "naar-gen-media terminou com ${rc}")
endif()
execute_process(
  COMMAND "${NAAR_EXE}" --export "${WORK_DIR}/curto.naar" --preset web-h264
    --out "${WORK_DIR}/curto_saida.mp4" --report "${WORK_DIR}/curto.json"
    --data-dir "${WORK_DIR}/dados"
  RESULT_VARIABLE rc TIMEOUT 120)
if(rc EQUAL 6)
  message(STATUS "NAAR_SKIP: sem codificador H.264 nesta máquina")
  return()
elseif(NOT rc EQUAL 0)
  message(FATAL_ERROR "exportação curta terminou com ${rc}")
endif()
file(READ "${WORK_DIR}/curto.json" json)
string(JSON encoder GET "${json}" video_encoder)
if(NOT encoder STREQUAL "h264_nvenc")
  message(STATUS "NAAR_SKIP: o codificador desta máquina é ${encoder}; a meta é com NVENC")
  return()
endif()

if(NOT EXISTS "${MEDIA_DIR}/export.naar")
  execute_process(COMMAND "${GEN_EXE}" exportacao "${MEDIA_DIR}"
    RESULT_VARIABLE rc OUTPUT_QUIET TIMEOUT 600)
  if(NOT rc EQUAL 0)
    message(FATAL_ERROR "naar-gen-media exportacao terminou com ${rc}")
  endif()
endif()

set(range "")
if(NOT CONFIG STREQUAL "Release")
  set(range --end 10)
endif()
execute_process(
  COMMAND "${NAAR_EXE}" --export "${MEDIA_DIR}/export.naar" --preset web-h264
    --out "${WORK_DIR}/export.mp4" --report "${WORK_DIR}/export.json"
    --data-dir "${WORK_DIR}/dados" ${range}
  RESULT_VARIABLE rc TIMEOUT 900)
if(NOT rc EQUAL 0)
  message(FATAL_ERROR "exportação de export.naar terminou com ${rc}")
endif()
file(READ "${WORK_DIR}/export.json" json)
string(JSON speed GET "${json}" speed_x_realtime)
string(JSON frames GET "${json}" video_frames)
string(JSON seconds GET "${json}" export_seconds)
string(JSON decoders GET "${json}" hardware_decoders)
message(STATUS "${frames} quadros em ${seconds} s: ${speed}x o tempo real "
               "(decodificação na GPU: ${decoders})")
if(CONFIG STREQUAL "Release")
  if(NOT frames EQUAL 7320)  # (120 s + 2 s de cauda) a 60 qps
    message(FATAL_ERROR "${frames} quadros (esperados 7320)")
  endif()
  if(speed LESS 3)
    message(FATAL_ERROR "${speed}x o tempo real (meta: 3x)")
  endif()
endif()
