find_package(doctest CONFIG REQUIRED)

# Apoio comum: mídia de teste e render offline.
add_library(naar_test_support STATIC common/render_support.h common/render_support.cpp
  common/ofx_support.h common/headless_gui.h)
target_include_directories(naar_test_support PUBLIC common)
target_link_libraries(naar_test_support PUBLIC naar_audio naar_model naar_platform)
naar_target_defaults(naar_test_support)

add_subdirectory(plugins)

# --- Testes unitários: um arquivo por módulo --------------------------------
add_executable(naar_unit_tests
  unit/main.cpp
  unit/core_test.cpp
  unit/platform_test.cpp
  unit/audio_test.cpp
  unit/plugins_test.cpp
  unit/model_test.cpp
  unit/note_editor_test.cpp
  unit/export_dialog_test.cpp
  unit/engine_test.cpp
  unit/shortcuts_test.cpp
  unit/audio_controller_test.cpp
  unit/version_test.cpp)
target_link_libraries(naar_unit_tests PRIVATE naar_rtcheck naar_core naar_platform naar_plugins
  naar_scanner naar_audio naar_studio naar_test_support vst3::pluginterfaces doctest::doctest)
naar_target_defaults(naar_unit_tests)
# Os executáveis cujas informações de versão o version_test.cpp confere.
target_compile_definitions(naar_unit_tests PRIVATE
  NAAR_EXE_PATH="$<TARGET_FILE:naar>"
  NAAR_SCAN_EXE_PATH="$<TARGET_FILE:naar-scan>"
  NAAR_PLUGHOST_EXE_PATH="$<TARGET_FILE:naar-plughost>"
  NAAR_OFXHOST_EXE_PATH="$<TARGET_FILE:naar-ofxhost>"
  # Ponte de 32 bits (etapa 9): copiada para a pasta do naar-plughost.exe.
  NAAR_HAS_BRIDGE32=$<BOOL:$<TARGET_EXISTS:naar_bridge32>>)
target_link_libraries(naar_unit_tests PRIVATE version)
add_dependencies(naar_unit_tests naar naar-scan naar-plughost naar-ofxhost)
add_test(NAME unit COMMAND naar_unit_tests --no-intro --duration=true)

# --- Vídeo (etapa 6): decodificação, cache, preview e sincronia --------------
# Medem tempo real (seek, quadros perdidos): rodam sozinhos.
add_executable(naar_video_tests
  unit/main.cpp
  video/video_support.h video/video_support.cpp
  video/video_test.cpp
  video/proxy_test.cpp
  video/composition_test.cpp
  video/overlay_test.cpp)
target_link_libraries(naar_video_tests PRIVATE naar_rtcheck naar_core naar_platform naar_audio
  naar_video naar_ofx naar_studio naar_testmedia naar_test_support doctest::doctest)
target_compile_definitions(naar_video_tests PRIVATE
  NAAR_TEST_OFX_DIR="${NAAR_TEST_OFX_DIR}/$<CONFIG>"
  NAAR_OFXHOST_EXE_PATH="$<TARGET_FILE:naar-ofxhost>")
naar_target_defaults(naar_video_tests)
add_dependencies(naar_video_tests naar-ofx-test naar-ofxhost)
add_test(NAME video COMMAND naar_video_tests --no-intro --duration=true)
set_tests_properties(video PROPERTIES RUN_SERIAL TRUE)

# --- Host OFX com o naar-ofx-test (etapa 8) ----------------------------------
add_executable(naar_ofx_tests unit/main.cpp ofx/ofx_test.cpp)
target_link_libraries(naar_ofx_tests PRIVATE naar_rtcheck naar_core naar_ofx naar_test_support
  doctest::doctest)
target_compile_definitions(naar_ofx_tests PRIVATE
  NAAR_TEST_OFX_DIR="${NAAR_TEST_OFX_DIR}/$<CONFIG>"
  NAAR_OFXHOST_EXE_PATH="$<TARGET_FILE:naar-ofxhost>")
naar_target_defaults(naar_ofx_tests)
add_dependencies(naar_ofx_tests naar-ofx-test naar-ofxhost)
add_test(NAME ofx COMMAND naar_ofx_tests --no-intro --duration=true)

# --- Testes de integração: o naar.exe de verdade ----------------------------
add_test(NAME integration.startup
  COMMAND ${CMAKE_COMMAND}
    -DNAAR_EXE=$<TARGET_FILE:naar>
    -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/integration/startup-$<CONFIG>
    -P ${CMAKE_CURRENT_SOURCE_DIR}/integration/startup_test.cmake)

# Trilha de teste tocando de verdade no WASAPI (pulado sem dispositivo).
foreach(mode shared exclusive)
  add_test(NAME integration.audio_${mode}
    COMMAND ${CMAKE_COMMAND}
      -DNAAR_EXE=$<TARGET_FILE:naar>
      -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/integration/audio-${mode}-$<CONFIG>
      -DPLUGIN=${NAAR_TEST_VST3_DIR}/$<CONFIG>/naar-params.vst3
      -DMODE=${mode}
      -DBLOCK=128
      -DSECONDS=5
      -P ${CMAKE_CURRENT_SOURCE_DIR}/integration/audio_test.cmake)
  set_tests_properties(integration.audio_${mode} PROPERTIES SKIP_REGULAR_EXPRESSION "NAAR_SKIP"
    RESOURCE_LOCK audio_device)
endforeach()

# Kernel Streaming WaveRT (etapa 3, D-054, D-057). Bloco 128: o teste confere o
# caminho até o driver; 64 amostras é a medição do critério 2, que depende de a
# máquina estar livre. Aceita até 0,5% de falhas (D-057).
add_test(NAME integration.audio_ks
  COMMAND ${CMAKE_COMMAND}
    -DNAAR_EXE=$<TARGET_FILE:naar>
    -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/integration/audio-ks-$<CONFIG>
    -DPLUGIN=${NAAR_TEST_VST3_DIR}/$<CONFIG>/naar-params.vst3
    -DMODE=exclusive
    -DAPI=ks
    -DBLOCK=128
    -DMAX_UNDERRUN_PERMILLE=5
    -DSECONDS=5
    -P ${CMAKE_CURRENT_SOURCE_DIR}/integration/audio_test.cmake)
set_tests_properties(integration.audio_ks PROPERTIES SKIP_REGULAR_EXPRESSION "NAAR_SKIP"
  RESOURCE_LOCK audio_device)

add_test(NAME integration.crash_dump
  COMMAND ${CMAKE_COMMAND}
    -DNAAR_EXE=$<TARGET_FILE:naar>
    -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/integration/crash-$<CONFIG>
    -P ${CMAKE_CURRENT_SOURCE_DIR}/integration/crash_dump_test.cmake)

# Critério 5 da etapa 2: matar o processo durante a edição e recuperar.
add_executable(naar_recovery_test integration/recovery_test.cpp)
target_link_libraries(naar_recovery_test PRIVATE naar_test_support naar_testmedia)
naar_target_defaults(naar_recovery_test)
add_test(NAME integration.recovery
  COMMAND naar_recovery_test $<TARGET_FILE:naar>
    ${CMAKE_CURRENT_BINARY_DIR}/integration/recovery-$<CONFIG>)
# Etapa 6: o mesmo com um vídeo (clips vinculados, preview e miniaturas na janela).
add_test(NAME integration.recovery_video
  COMMAND naar_recovery_test $<TARGET_FILE:naar>
    ${CMAKE_CURRENT_BINARY_DIR}/integration/recovery-video-$<CONFIG> --video)
# Critério 1 da etapa 2: 32 trilhas tocando com carga do callback < 10%.
add_test(NAME integration.bench_audio32
  COMMAND ${CMAKE_COMMAND}
    -DNAAR_EXE=$<TARGET_FILE:naar>
    -DGEN_EXE=$<TARGET_FILE:naar-gen-media>
    -DMEDIA_DIR=${CMAKE_CURRENT_BINARY_DIR}/integration/bench-midia
    -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/integration/bench-$<CONFIG>
    -DCONFIG=$<CONFIG>
    -P ${CMAKE_CURRENT_SOURCE_DIR}/integration/bench_test.cmake)
set_tests_properties(integration.bench_audio32 PROPERTIES RUN_SERIAL TRUE)

# Etapa 7: exportação (seção 11). Os quatro critérios, um teste cada.
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME integration.export_sync
  COMMAND ${CMAKE_COMMAND}
    -DNAAR_EXE=$<TARGET_FILE:naar>
    -DGEN_EXE=$<TARGET_FILE:naar-gen-media>
    -DPYTHON=${Python3_EXECUTABLE}
    -DCHECK_SYNC=${PROJECT_SOURCE_DIR}/tools/check_sync.py
    -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/integration/export-sync-$<CONFIG>
    -P ${CMAKE_CURRENT_SOURCE_DIR}/integration/export_sync_test.cmake)
add_test(NAME integration.export_determinism
  COMMAND ${CMAKE_COMMAND}
    -DNAAR_EXE=$<TARGET_FILE:naar>
    -DGEN_EXE=$<TARGET_FILE:naar-gen-media>
    -DMEDIA_DIR=${CMAKE_CURRENT_BINARY_DIR}/integration/bench-midia
    -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/integration/export-determinism-$<CONFIG>
    -P ${CMAKE_CURRENT_SOURCE_DIR}/integration/export_determinism_test.cmake)
add_test(NAME integration.export_speed
  COMMAND ${CMAKE_COMMAND}
    -DNAAR_EXE=$<TARGET_FILE:naar>
    -DGEN_EXE=$<TARGET_FILE:naar-gen-media>
    -DMEDIA_DIR=${CMAKE_CURRENT_BINARY_DIR}/integration/export-midia
    -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/integration/export-speed-$<CONFIG>
    -DCONFIG=$<CONFIG>
    -P ${CMAKE_CURRENT_SOURCE_DIR}/integration/export_speed_test.cmake)
foreach(player windows vlc)
  add_test(NAME integration.export_player_${player}
    COMMAND ${CMAKE_COMMAND}
      -DNAAR_EXE=$<TARGET_FILE:naar>
      -DGEN_EXE=$<TARGET_FILE:naar-gen-media>
      -DPLAYER=${player}
      -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/integration/export-player-${player}-$<CONFIG>
      -P ${CMAKE_CURRENT_SOURCE_DIR}/integration/export_players_test.cmake)
endforeach()
# A medida de velocidade e as que usam a mídia do bench não dividem a máquina;
# a do bench e a de determinismo dividem a pasta da mídia.
set_tests_properties(integration.export_speed integration.export_determinism PROPERTIES
  RUN_SERIAL TRUE)
set_tests_properties(integration.export_speed integration.export_player_vlc
  integration.export_player_windows PROPERTIES
  SKIP_REGULAR_EXPRESSION "NAAR_SKIP")

# Etapa 10, critério 3 (D-112): uso contínuo, em miniatura (as 8 horas rodam
# por tools/soak.ps1).
add_test(NAME integration.soak
  COMMAND ${CMAKE_COMMAND}
    -DNAAR_EXE=$<TARGET_FILE:naar>
    -DGEN_EXE=$<TARGET_FILE:naar-gen-media>
    -DLATENCY_VST3=${NAAR_TEST_VST3_DIR}/$<CONFIG>/naar-latency.vst3
    -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/integration/soak-$<CONFIG>
    -DCONFIG=$<CONFIG>
    -P ${CMAKE_CURRENT_SOURCE_DIR}/integration/soak_test.cmake)
set_tests_properties(integration.soak PROPERTIES RUN_SERIAL TRUE
  SKIP_REGULAR_EXPRESSION "NAAR_SKIP")

# Etapa 10, critério 1 (D-109): o instalador (Release, com o Inno Setup).
find_program(NAAR_POWERSHELL NAMES pwsh powershell REQUIRED)
add_test(NAME integration.installer
  COMMAND ${CMAKE_COMMAND}
    -DCONFIG=$<CONFIG>
    -DISCC=${NAAR_ISCC}
    -DBIN_DIR=$<TARGET_FILE_DIR:naar>
    -DCRT_DIR=${NAAR_CRT_DIR}
    -DVCPKG_SHARE=${NAAR_VCPKG_SHARE}
    -DVERSION=${PROJECT_VERSION}
    -DINSTALLER_SCRIPT=${NAAR_INSTALLER_SCRIPT}
    -DEMPTY_PROJECT=${PROJECT_SOURCE_DIR}/tests/bench/vazio.naar
    -DPOWERSHELL=${NAAR_POWERSHELL}
    -DCHECK_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/integration/installer_check.ps1
    -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/integration/installer-$<CONFIG>
    -P ${CMAKE_CURRENT_SOURCE_DIR}/integration/installer_test.cmake)
set_tests_properties(integration.installer PROPERTIES RUN_SERIAL TRUE
  SKIP_REGULAR_EXPRESSION "NAAR_SKIP")