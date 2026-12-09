find_package(doctest CONFIG REQUIRED)

# --- Testes unitários: um arquivo por módulo --------------------------------
add_executable(naar_unit_tests
  unit/main.cpp
  unit/core_test.cpp
  unit/platform_test.cpp)
target_link_libraries(naar_unit_tests PRIVATE naar_rtcheck naar_core naar_platform doctest::doctest)
naar_target_defaults(naar_unit_tests)
add_test(NAME unit COMMAND naar_unit_tests --no-intro --duration=true)

# --- Testes de integração: o naar.exe de verdade ----------------------------
add_test(NAME integration.startup
  COMMAND ${CMAKE_COMMAND}
    -DNAAR_EXE=$<TARGET_FILE:naar>
    -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/integration/startup-$<CONFIG>
    -P ${CMAKE_CURRENT_SOURCE_DIR}/integration/startup_test.cmake)

add_test(NAME integration.crash_dump
  COMMAND ${CMAKE_COMMAND}
    -DNAAR_EXE=$<TARGET_FILE:naar>
    -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/integration/crash-$<CONFIG>
    -P ${CMAKE_CURRENT_SOURCE_DIR}/integration/crash_dump_test.cmake)
