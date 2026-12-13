# Plugins VST3 de teste (seção 15). Cada um vira um pacote
#   ${NAAR_TEST_VST3_DIR}/<config>/<nome>.vst3/Contents/x86_64-win/<nome>.vst3
# Os de varredura (crash-scan, hang-scan) não têm moduleinfo.json, para
# obrigar o naar-scan.exe a carregar a DLL.

set(NAAR_TEST_VST3_DIR "${CMAKE_CURRENT_BINARY_DIR}/vst3" CACHE INTERNAL "")

function(naar_test_plugin name kind subcategories moduleinfo)
  add_library(${name} MODULE naar_test_plugin.cpp ${NAAR_VST3_PLUGIN_MAIN_SOURCES})
  target_compile_definitions(${name} PRIVATE
    NAAR_TP_KIND=${kind}
    NAAR_TP_NAME="${name}"
    NAAR_TP_SUBCATEGORIES="${subcategories}"
    UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
  target_compile_options(${name} PRIVATE /W3 /utf-8 /permissive-)
  target_link_libraries(${name} PRIVATE vst3::sdk user32 gdi32)
  set(bundle "${NAAR_TEST_VST3_DIR}/$<CONFIG>/${name}.vst3")
  set_target_properties(${name} PROPERTIES
    PREFIX ""
    SUFFIX ".vst3"
    LIBRARY_OUTPUT_DIRECTORY "${bundle}/Contents/x86_64-win"
    FOLDER "tests/plugins")
  if(moduleinfo)
    add_custom_command(TARGET ${name} POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E make_directory "${bundle}/Contents/Resources"
      COMMAND "${NAAR_VST3_MODULEINFOTOOL}" -create -version 1.0.0 -path "${bundle}"
              -output "${bundle}/Contents/Resources/moduleinfo.json"
      VERBATIM)
  endif()
endfunction()

naar_test_plugin(naar-params     1 "Instrument|Synth" ON)
naar_test_plugin(naar-crash      2 "Fx"               OFF)
naar_test_plugin(naar-hang       3 "Fx"               OFF)
naar_test_plugin(naar-latency    4 "Fx"               OFF)
naar_test_plugin(naar-nan        5 "Fx"               OFF)
naar_test_plugin(naar-crash-scan 6 "Fx"               OFF)
naar_test_plugin(naar-hang-scan  7 "Fx"               OFF)

add_custom_target(naar_test_plugins DEPENDS
  naar-params naar-crash naar-hang naar-latency naar-nan naar-crash-scan naar-hang-scan)

# --- Testes com os plugins: host, editor, motor, varredura e terceiros -------
add_executable(naar_plugin_tests main.cpp test_support.h host_test.cpp scanner_test.cpp
  engine_test.cpp third_party_test.cpp)
target_link_libraries(naar_plugin_tests PRIVATE
  naar_rtcheck naar_core naar_platform naar_plugins naar_scanner naar_audio naar_studio
  naar_test_support doctest::doctest)
target_compile_definitions(naar_plugin_tests PRIVATE
  NAAR_TEST_VST3_DIR="${NAAR_TEST_VST3_DIR}/$<CONFIG>"
  NAAR_SCAN_EXE="$<TARGET_FILE:naar-scan>")
naar_target_defaults(naar_plugin_tests)
add_dependencies(naar_plugin_tests naar_test_plugins naar-scan)
add_test(NAME plugins COMMAND naar_plugin_tests --no-intro --duration=true)
