# Critério 3 da etapa 10 (D-112), em miniatura: o naar.exe --soak-project
# alterna um projeto com plugins e um com vídeo, em loop, e registra a RAM.
# Aqui são ~2 minutos, em ciclos de 18 s, com um efeito VST3 de teste
# (naar-latency) nas trilhas; as 8 horas com os projetos do bench completo
# rodam por tools/soak.ps1 e vão para docs/MEDICOES.md. Confere que o teste
# chega ao fim, que os dois projetos tocaram (som e quadros) sem queda de
# plugin, falta de disco nem NaN, e que a RAM foi amostrada. Quadros perdidos
# só são registrados: sem GPU (CI) e com a máquina carregada, perdem-se alguns.

file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}/vst3")
# Só o naar-latency: a pasta de teste tem plugins que caem e travam de
# propósito.
file(COPY "${LATENCY_VST3}" DESTINATION "${WORK_DIR}/vst3")

foreach(step "bench;${WORK_DIR};--minutos;0.5;--trilhas;4"
             "plugins;${WORK_DIR};--vst3;${WORK_DIR}/vst3;--trilhas;4"
             "video-bench;${WORK_DIR};--segundos;5")
  execute_process(COMMAND "${GEN_EXE}" ${step} RESULT_VARIABLE rc OUTPUT_QUIET TIMEOUT 300)
  if(NOT rc EQUAL 0)
    message(FATAL_ERROR "naar-gen-media ${step} terminou com ${rc}")
  endif()
endforeach()

set(out "${WORK_DIR}/soak.json")
execute_process(
  COMMAND "${NAAR_EXE}" --soak-project "${WORK_DIR}/plugins.naar"
    --soak-project "${WORK_DIR}/video1080.naar"
    --soak-hours 0.03 --soak-minutes 0.3 --soak-sample-seconds 2
    --out "${out}" --data-dir "${WORK_DIR}/dados"
  RESULT_VARIABLE rc TIMEOUT 600)
if(rc EQUAL 5)
  message(STATUS "NAAR_SKIP: sem Direct3D 11")
  return()
endif()
if(NOT rc EQUAL 0)
  message(FATAL_ERROR "naar.exe --soak-project terminou com ${rc}")
endif()

file(READ "${out}" json)
foreach(key completed cycles project_opens video_presented_frames video_dropped_frames
            disk_underruns nonfinite_blocks plugin_crashes ram_growth_percent max_private_mb)
  string(JSON ${key} GET "${json}" ${key})
endforeach()
string(JSON samples LENGTH "${json}" samples)
# As amostras dizem quando os quadros se perderam: a soma delas não passa do
# total (o que vem depois da última amostra só entra nele).
set(sampled_presented 0)
set(sampled_dropped 0)
math(EXPR last_sample "${samples} - 1")
foreach(i RANGE ${last_sample})
  string(JSON n GET "${json}" samples ${i} video_presented_frames)
  math(EXPR sampled_presented "${sampled_presented} + ${n}")
  string(JSON n GET "${json}" samples ${i} video_dropped_frames)
  math(EXPR sampled_dropped "${sampled_dropped} + ${n}")
  string(JSON cpu GET "${json}" samples ${i} machine_cpu_percent)
  if(cpu LESS 0 OR cpu GREATER 100)
    message(FATAL_ERROR "amostra ${i} com a CPU da máquina em ${cpu}%")
  endif()
endforeach()
message(STATUS "${cycles} ciclos, ${project_opens} aberturas, ${samples} amostras: "
               "${video_presented_frames} quadros (${video_dropped_frames} perdidos), "
               "RAM privada máx. ${max_private_mb} MB, crescimento ${ram_growth_percent}%")
if(NOT completed STREQUAL "ON" AND NOT completed STREQUAL "true")
  message(FATAL_ERROR "o soak não chegou ao fim")
endif()
if(project_opens LESS 5 OR samples LESS 20)
  message(FATAL_ERROR "só ${project_opens} aberturas e ${samples} amostras")
endif()
if(video_presented_frames LESS 100)
  message(FATAL_ERROR "o projeto de vídeo mostrou só ${video_presented_frames} quadros")
endif()
if(sampled_presented LESS 100 OR sampled_presented GREATER video_presented_frames OR
   sampled_dropped GREATER video_dropped_frames)
  message(FATAL_ERROR "as amostras somam ${sampled_presented} quadros e ${sampled_dropped} "
                      "perdidos; o total diz ${video_presented_frames} e ${video_dropped_frames}")
endif()
if(NOT plugin_crashes EQUAL 0 OR NOT disk_underruns EQUAL 0 OR NOT nonfinite_blocks EQUAL 0)
  message(FATAL_ERROR "plugin caiu (${plugin_crashes}), faltou disco (${disk_underruns}) "
                      "ou saiu NaN (${nonfinite_blocks})")
endif()
