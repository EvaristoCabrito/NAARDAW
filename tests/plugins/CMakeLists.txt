# Plugins VST3 de teste (seção 15). Cada um vira um pacote
#   ${NAAR_TEST_VST3_DIR}/<config>/<nome>.vst3/Contents/x86_64-win/<nome>.vst3
# Os de varredura (crash-scan, hang-scan) não têm moduleinfo.json, para
# obrigar o naar-scan.exe a carregar a DLL. No build da ponte de 32 bits
# (NAAR_BRIDGE_ONLY), alguns deles em Contents/x86-win, todos sem
# moduleinfo.json: a varredura passa pelo naar-scan32.exe.

set(NAAR_TEST_VST3_DIR "${CMAKE_CURRENT_BINARY_DIR}/vst3" CACHE INTERNAL "")
if(CMAKE_SIZEOF_VOID_P EQUAL 4)
  set(_vst3_arch "x86-win")
else()
  set(_vst3_arch "x86_64-win")
endif()

function(naar_test_plugin name kind subcategories moduleinfo)
  add_library(${name} MODULE naar_test_plugin.cpp ${NAAR_VST3_PLUGIN_MAIN_SOURCES})
  if(CMAKE_SIZEOF_VOID_P EQUAL 4)
    target_sources(${name} PRIVATE naar_test_plugin_x86.def)
  endif()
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
    LIBRARY_OUTPUT_DIRECTORY "${bundle}/Contents/${_vst3_arch}"
    FOLDER "tests/plugins")
  if(moduleinfo AND NOT NAAR_BRIDGE_ONLY)
    add_custom_command(TARGET ${name} POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E make_directory "${bundle}/Contents/Resources"
      COMMAND "${NAAR_VST3_MODULEINFOTOOL}" -create -version 1.0.0 -path "${bundle}"
              -output "${bundle}/Contents/Resources/moduleinfo.json"
      VERBATIM)
  endif()
endfunction()

naar_test_plugin(naar-params     1 "Instrument|Synth" ON)
naar_test_plugin(naar-crash      2 "Fx"               OFF)
naar_test_plugin(naar-crash-scan 6 "Fx"               OFF)
if(NOT NAAR_BRIDGE_ONLY)
  naar_test_plugin(naar-hang      3 "Fx"               OFF)
  naar_test_plugin(naar-latency   4 "Fx"               OFF)
  naar_test_plugin(naar-nan       5 "Fx"               OFF)
  naar_test_plugin(naar-hang-scan 7 "Fx"               OFF)
endif()

# Os mesmos plugins em CLAP: ${NAAR_TEST_CLAP_DIR}/<config>/<nome>.clap.
set(NAAR_TEST_CLAP_DIR "${CMAKE_CURRENT_BINARY_DIR}/clap" CACHE INTERNAL "")

function(naar_test_plugin_clap name kind)
  set(target ${name}-clap)
  add_library(${target} MODULE naar_test_plugin_clap.cpp)
  target_compile_definitions(${target} PRIVATE
    NAAR_TP_KIND=${kind}
    NAAR_TP_NAME="${name}"
    UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
  target_compile_options(${target} PRIVATE /W3 /utf-8 /permissive-)
  target_link_libraries(${target} PRIVATE clap user32 gdi32)
  set_target_properties(${target} PROPERTIES
    PREFIX ""
    OUTPUT_NAME ${name}
    SUFFIX ".clap"
    LIBRARY_OUTPUT_DIRECTORY "${NAAR_TEST_CLAP_DIR}/$<CONFIG>"
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/clap-lib/$<CONFIG>"
    FOLDER "tests/plugins")
endfunction()

naar_test_plugin_clap(naar-params     1)
naar_test_plugin_clap(naar-crash      2)
naar_test_plugin_clap(naar-crash-scan 6)

# Ponte de 32 bits: só estes, em
#   ${NAAR_BRIDGE32_DIR}/tests/plugins/{vst3,clap}/<config>/.
if(NAAR_BRIDGE_ONLY)
  add_custom_target(naar_test_plugins DEPENDS naar-params naar-crash naar-crash-scan
    naar-params-clap naar-crash-clap naar-crash-scan-clap)
  return()
endif()

naar_test_plugin_clap(naar-hang       3)
naar_test_plugin_clap(naar-latency    4)
naar_test_plugin_clap(naar-nan        5)
naar_test_plugin_clap(naar-hang-scan  7)

# Plugin OFX de teste (seção 15):
#   ${NAAR_TEST_OFX_DIR}/<config>/naar-ofx-test.ofx.bundle/Contents/Win64/naar-ofx-test.ofx
set(NAAR_TEST_OFX_DIR "${CMAKE_CURRENT_BINARY_DIR}/ofx" CACHE INTERNAL "")
function(naar_test_ofx name)
  add_library(${name} MODULE naar_ofx_test.cpp)
  # A biblioteca de suporte do OpenFX 1.4 ainda usa std::auto_ptr nos headers.
  target_compile_definitions(${name} PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN
    _HAS_AUTO_PTR_ETC=1 _SILENCE_CXX17_ADAPTOR_TYPEDEFS_DEPRECATION_WARNING ${ARGN})
  target_compile_options(${name} PRIVATE /W3 /utf-8 /permissive-)
  target_link_libraries(${name} PRIVATE unofficial::openfx::OfxSupport opengl32)
  set_target_properties(${name} PROPERTIES
    PREFIX ""
    SUFFIX ".ofx"
    LIBRARY_OUTPUT_DIRECTORY "${NAAR_TEST_OFX_DIR}/$<CONFIG>/${name}.ofx.bundle/Contents/Win64"
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/ofx-lib/$<CONFIG>"
    FOLDER "tests/plugins")
endfunction()
naar_test_ofx(naar-ofx-test)
naar_test_ofx(naar-ofx-crash NAAR_OFX_CRASH)

# Pacote LV2 de teste (etapa 9):
#   ${NAAR_TEST_LV2_DIR}/<config>/naar-lv2-test.lv2/{manifest.ttl, naar-lv2-test.ttl,
#   naar-lv2-test.dll, naar-lv2-test-ui.dll}
set(NAAR_TEST_LV2_DIR "${CMAKE_CURRENT_BINARY_DIR}/lv2" CACHE INTERNAL "")
set(_lv2_bundle "${NAAR_TEST_LV2_DIR}/$<CONFIG>/naar-lv2-test.lv2")
set(_lv2_ttl ${CMAKE_CURRENT_SOURCE_DIR}/lv2/manifest.ttl
  ${CMAKE_CURRENT_SOURCE_DIR}/lv2/naar-lv2-test.ttl)
add_library(naar-lv2-test MODULE naar_lv2_test.cpp)
add_library(naar-lv2-test-ui MODULE naar_lv2_test_ui.cpp)
foreach(_t naar-lv2-test naar-lv2-test-ui)
  target_compile_definitions(${_t} PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
  target_compile_options(${_t} PRIVATE /W3 /utf-8 /permissive-)
  target_include_directories(${_t} SYSTEM PRIVATE
    "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/include")
  set_target_properties(${_t} PROPERTIES
    PREFIX ""
    LIBRARY_OUTPUT_DIRECTORY "${_lv2_bundle}"
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/lv2-lib/$<CONFIG>"
    FOLDER "tests/plugins")
endforeach()
target_link_libraries(naar-lv2-test-ui PRIVATE user32)
# Os .ttl vão junto da DLL; mudar um deles recompila e copia de novo.
set_property(SOURCE naar_lv2_test.cpp APPEND PROPERTY OBJECT_DEPENDS ${_lv2_ttl})
add_custom_command(TARGET naar-lv2-test POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different ${_lv2_ttl} "${_lv2_bundle}"
  VERBATIM)

add_custom_target(naar_test_plugins DEPENDS naar-ofx-test naar-ofx-crash
  naar-lv2-test naar-lv2-test-ui
  naar-params naar-crash naar-hang naar-latency naar-nan naar-crash-scan naar-hang-scan
  naar-params-clap naar-crash-clap naar-hang-clap naar-latency-clap naar-nan-clap
  naar-crash-scan-clap naar-hang-scan-clap)

# --- Testes com os plugins: host, editor, motor, varredura e terceiros -------
add_executable(naar_plugin_tests main.cpp test_support.h host_test.cpp clap_test.cpp scanner_test.cpp
  engine_test.cpp third_party_test.cpp sandbox_test.cpp record_test.cpp
  automation_record_test.cpp export_test.cpp note_expression_test.cpp bridge32_test.cpp
  lv2_test.cpp)
target_link_libraries(naar_plugin_tests PRIVATE
  naar_rtcheck naar_core naar_platform naar_plugins naar_scanner naar_audio naar_studio
  naar_test_support doctest::doctest)
target_compile_definitions(naar_plugin_tests PRIVATE
  NAAR_TEST_VST3_DIR="${NAAR_TEST_VST3_DIR}/$<CONFIG>"
  NAAR_TEST_CLAP_DIR="${NAAR_TEST_CLAP_DIR}/$<CONFIG>"
  NAAR_TEST_OFX_DIR="${NAAR_TEST_OFX_DIR}/$<CONFIG>"
  NAAR_TEST_LV2_DIR="${NAAR_TEST_LV2_DIR}/$<CONFIG>"
  NAAR_SCAN_EXE="$<TARGET_FILE:naar-scan>"
  NAAR_PLUGHOST_EXE="$<TARGET_FILE:naar-plughost>")
naar_target_defaults(naar_plugin_tests)
add_dependencies(naar_plugin_tests naar_test_plugins naar-scan naar-plughost)
# Ponte de 32 bits (etapa 9): os plugins de teste x86 e os executáveis 32,
# copiados para a pasta do naar-plughost.exe.
if(TARGET naar_bridge32)
  target_compile_definitions(naar_plugin_tests PRIVATE NAAR_HAS_BRIDGE32=1
    NAAR_TEST_VST3_X86_DIR="${NAAR_BRIDGE32_DIR}/tests/plugins/vst3/$<CONFIG>"
    NAAR_TEST_CLAP_X86_DIR="${NAAR_BRIDGE32_DIR}/tests/plugins/clap/$<CONFIG>")
  add_dependencies(naar_plugin_tests naar_bridge32)
else()
  target_compile_definitions(naar_plugin_tests PRIVATE NAAR_HAS_BRIDGE32=0)
endif()
# A naar-lilv.dll (carga adiada) ao lado do executável dos testes.
add_custom_command(TARGET naar_plugin_tests POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:naar_lilv_dll>
          $<TARGET_FILE_DIR:naar_plugin_tests>
  VERBATIM)
add_test(NAME plugins COMMAND naar_plugin_tests --no-intro --duration=true)
