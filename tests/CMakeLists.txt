find_package(doctest CONFIG REQUIRED)

add_subdirectory(plugins)

# --- Testes unitários: um arquivo por módulo --------------------------------
add_executable(naar_unit_tests
  unit/main.cpp
  unit/core_test.cpp
  unit/platform_test.cpp
  unit/audio_test.cpp
  unit/plugins_test.cpp
  unit/model_test.cpp)
target_link_libraries(naar_unit_tests PRIVATE naar_rtcheck naar_core naar_platform naar_plugins
  naar_scanner naar_audio naar_studio vst3::pluginterfaces doctest::doctest)
naar_target_defaults(naar_unit_tests)
add_test(NAME unit COMMAND naar_unit_tests --no-intro --duration=true)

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
  set_tests_properties(integration.audio_${mode} PROPERTIES SKIP_REGULAR_EXPRESSION "NAAR_SKIP")
endforeach()

add_test(NAME integration.crash_dump
  COMMAND ${CMAKE_COMMAND}
    -DNAAR_EXE=$<TARGET_FILE:naar>
    -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/integration/crash-$<CONFIG>
    -P ${CMAKE_CURRENT_SOURCE_DIR}/integration/crash_dump_test.cmake)
