# Abre o naar.exe com --measure-audio: a trilha de teste toca o naar-params
# (arpejo e varredura de parâmetro) por SECONDS segundos no modo MODE e grava
# os números. API=ks usa o Kernel Streaming (etapa 3). Sem dispositivo de
# áudio utilizável (máquina de CI, ou o pino ocupado por outro programa no
# Kernel Streaming) o teste é pulado com o motivo.
# Em Debug, uma violação do verificador da thread de áudio derruba o processo
# (código 0xE0AA0003) e o teste falha com o relatório da pilha.
# MAX_UNDERRUN_PERMILLE (padrão 0): falhas aceitas, em milésimos das chamadas.
# Só o Kernel Streaming usa: ele confere a posição do DMA a cada período e conta
# também o atraso do Windows em acordar a thread com a máquina ocupada (D-059).

file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")
set(out "${WORK_DIR}/audio.json")

set(args --measure-audio ${SECONDS} --audio-mode ${MODE} --audio-plugin "${PLUGIN}"
  --out "${out}" --data-dir "${WORK_DIR}/dados")
if(BLOCK)
  list(APPEND args --audio-block ${BLOCK})
endif()
if(API)
  list(APPEND args --audio-api ${API})
endif()
math(EXPR limit "${SECONDS} + 30")
execute_process(COMMAND "${NAAR_EXE}" ${args} RESULT_VARIABLE rc TIMEOUT ${limit})
if(NOT rc EQUAL 0)
  file(GLOB reports "${WORK_DIR}/dados/crashes/*.txt")
  set(report "")
  foreach(r IN LISTS reports)
    file(READ "${r}" text)
    string(APPEND report "\n${text}")
  endforeach()
  message(FATAL_ERROR "naar.exe --measure-audio terminou com ${rc}${report}")
endif()
if(NOT EXISTS "${out}")
  message(FATAL_ERROR "medição não gravada em ${out}")
endif()

file(READ "${out}" json)
string(JSON running GET "${json}" audio_running)
string(JSON error GET "${json}" audio_error)
if(NOT running)
  message(STATUS "NAAR_SKIP: sem dispositivo de áudio utilizável (${error})")
  return()
endif()
string(JSON callbacks GET "${json}" audio_callbacks)
string(JSON underruns GET "${json}" audio_underruns)
string(JSON overloads GET "${json}" audio_overloads)
string(JSON maxLoad GET "${json}" audio_max_load_percent)
string(JSON period GET "${json}" audio_period_frames)
string(JSON format GET "${json}" audio_sample_format)
string(JSON crashed GET "${json}" plugin_crashed)
string(JSON pluginName GET "${json}" plugin)
string(JSON api GET "${json}" audio_api)
message(STATUS "${api} ${MODE}, período ${period}, ${format}: ${callbacks} chamadas, "
               "${underruns} falhas, ${overloads} sobrecargas, carga máx ${maxLoad}%")
if(callbacks LESS 100)
  message(FATAL_ERROR "o callback de áudio quase não rodou (${callbacks})")
endif()
if(NOT pluginName STREQUAL "naar-params")
  message(FATAL_ERROR "o plugin de teste não carregou na trilha de medição (${pluginName})")
endif()
if(crashed)
  message(FATAL_ERROR "o plugin caiu durante a medição")
endif()
if(NOT DEFINED MAX_UNDERRUN_PERMILLE)
  set(MAX_UNDERRUN_PERMILLE 0)
endif()
math(EXPR allowed "${callbacks} * ${MAX_UNDERRUN_PERMILLE} / 1000")
if(underruns GREATER allowed)
  message(FATAL_ERROR "${underruns} falhas de áudio (aceitas: ${allowed})")
endif()
