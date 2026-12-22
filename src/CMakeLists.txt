# --- core: nada além da biblioteca padrão -----------------------------------
add_library(naar_core STATIC
  core/time.h core/time.cpp
  core/curve.h core/curve.cpp
  core/note_expression.h core/note_expression.cpp
  core/spsc_queue.h core/mpsc_queue.h core/cpu_relax.h
  core/log.h core/log.cpp
  core/rt_check.h core/rt_check.cpp
  core/mutex.h
  core/profile.h)
target_include_directories(naar_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}
  ${CMAKE_CURRENT_BINARY_DIR}/generated)
naar_target_defaults(naar_core)
naar_no_rtti(naar_core)
if(NAAR_PROFILE)
  target_link_libraries(naar_core PUBLIC Tracy::TracyClient)
endif()

# Nome, empresa e versão (do project() da raiz), para o código e os .rc.
configure_file(core/naar_version.h.in ${CMAKE_CURRENT_BINARY_DIR}/generated/naar_version.h @ONLY)

# Informações de versão de um executável: 1 naar.exe, 2 naar-scan.exe,
# 3 naar-plughost.exe, 4 naar-ofxhost.exe (app/version_info.rc). No build da
# ponte de 32 bits, 2 e 3 viram 5 naar-scan32.exe e 6 naar-plughost32.exe.
function(naar_version_info target kind)
  if(NAAR_BRIDGE_ONLY)
    math(EXPR kind "${kind} + 3")
  endif()
  target_sources(${target} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/app/version_info.rc)
  target_compile_definitions(${target} PRIVATE NAAR_RC_FILE=${kind})
endfunction()

# Substituição de operator new/delete do verificador da thread de áudio.
# OBJECT: os objetos entram direto em cada executável, antes da CRT.
add_library(naar_rtcheck OBJECT core/rt_check_new.cpp)
target_link_libraries(naar_rtcheck PRIVATE naar_core)
naar_target_defaults(naar_rtcheck)

# --- model: projeto, comandos com desfazer, arquivo .naar -------------------
add_library(naar_model STATIC
  model/project.h model/project.cpp
  model/undo.h model/undo.cpp
  model/edits.h model/edits.cpp
  model/project_file.h model/project_file.cpp)
target_link_libraries(naar_model PUBLIC naar_core PRIVATE yyjson::yyjson)
naar_target_defaults(naar_model)
naar_no_rtti(naar_model)

# --- platform/win -----------------------------------------------------------
add_library(naar_platform STATIC
  platform/win/paths.h platform/win/paths.cpp
  platform/win/crash.h platform/win/crash.cpp
  platform/win/rt_check_win.h platform/win/rt_check_win.cpp
  platform/win/process_stats.h platform/win/process_stats.cpp
  platform/win/d3d11_device.h platform/win/d3d11_device.cpp
  platform/win/files.h platform/win/files.cpp
  platform/win/file_dialog.h platform/win/file_dialog.cpp
  platform/win/null_audio_device.h platform/win/null_audio_device.cpp
  platform/audio_device.h
  platform/win/wasapi/sample_convert.h
  platform/win/wasapi/wasapi_device.cpp
  platform/win/wasapi/wasapi_capture.h platform/win/wasapi/wasapi_capture.cpp
  platform/win/endpoint.h platform/win/endpoint.cpp
  platform/win/ks/ks_device.cpp
  platform/midi_input.h
  platform/win/midi_input_winmm.cpp)
target_link_libraries(naar_platform PUBLIC naar_core d3d11 dxgi shell32 ole32 avrt dbghelp winmm
  ksuser cfgmgr32 delayimp)
naar_target_defaults(naar_platform)

# --- ipc: processos isolados (pipe de controle, abertura, mensagens) ---------
add_library(naar_ipc STATIC
  sandbox/wire.h
  sandbox/pipe_io.h sandbox/pipe_io.cpp
  sandbox/child_process.h sandbox/child_process.cpp)
target_link_libraries(naar_ipc PUBLIC naar_core naar_platform)
naar_target_defaults(naar_ipc)

# --- plugins: IPluginInstance e host VST3 -----------------------------------
# Com RTTI: os cabeçalhos do VST3 SDK podem usar dynamic_cast.
add_library(naar_plugins STATIC
  plugins/plugin_types.h plugins/plugin_types.cpp
  plugins/plugin_instance.h
  plugins/module_arch.h plugins/module_arch.cpp
  plugins/guarded_call.h plugins/guarded_call.cpp
  plugins/vst3/vst3_param_changes.h plugins/vst3/vst3_param_changes.cpp
  plugins/vst3/vst3_instance.h plugins/vst3/vst3_instance.cpp
  plugins/clap/clap_instance.h plugins/clap/clap_instance.cpp)
target_include_directories(naar_plugins PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(naar_plugins PUBLIC naar_core PRIVATE naar_vst3_hosting clap)
naar_target_defaults(naar_plugins)

# Host LV2 (etapa 9, via lilv): só no build de 64 bits. A ponte de 32 bits
# não leva o lilv (D-108).
if(NAAR_BRIDGE_ONLY)
  target_compile_definitions(naar_plugins PUBLIC NAAR_WITH_LV2=0)
else()
  # lilv, sratom, sord, serd e zix: bibliotecas C estáticas do vcpkg, que só
  # trazem pkg-config. Elas vão numa DLL própria, naar-lilv.dll, com as funções
  # de naar_lilv.def, carregada só quando um plugin LV2 é usado (/DELAYLOAD):
  # o naar.exe não leva os ~230 KB do lilv (seção 12).
  set(_naar_vcpkg "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}")
  add_library(naar_lilv_dll SHARED plugins/lv2/naar_lilv_dll.cpp plugins/lv2/naar_lilv.def)
  set_target_properties(naar_lilv_dll PROPERTIES OUTPUT_NAME naar-lilv)
  foreach(_lib lilv-0 sratom-0 sord-0 serd-0 zix-0)
    string(REPLACE "-" "_" _var "NAAR_LIB_${_lib}")
    find_library(${_var}_RELEASE NAMES ${_lib} PATHS "${_naar_vcpkg}/lib"
      NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH REQUIRED)
    find_library(${_var}_DEBUG NAMES ${_lib} PATHS "${_naar_vcpkg}/debug/lib"
      NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH REQUIRED)
    target_link_libraries(naar_lilv_dll PRIVATE
      "$<IF:$<CONFIG:Debug>,${${_var}_DEBUG},${${_var}_RELEASE}>")
  endforeach()
  target_link_options(naar_lilv_dll PRIVATE $<$<NOT:$<CONFIG:Debug>>:/OPT:REF /OPT:ICF>)
  # Para o host: os cabeçalhos (lilv.h vira dllimport sem LILV_STATIC) e a DLL
  # com carga adiada.
  add_library(naar_lilv INTERFACE)
  target_include_directories(naar_lilv SYSTEM INTERFACE "${_naar_vcpkg}/include/lilv-0"
    "${_naar_vcpkg}/include")
  target_link_libraries(naar_lilv INTERFACE naar_lilv_dll delayimp)
  # LNK4199: um executável que liga naar_plugins sem chegar ao host LV2
  # (naar-gen-media, testes de OFX) não importa nada da DLL; a carga adiada
  # dele fica sem efeito, e o aviso não diz nada.
  target_link_options(naar_lilv INTERFACE /DELAYLOAD:naar-lilv.dll /IGNORE:4199)
  target_sources(naar_plugins PRIVATE plugins/lv2/lv2_instance.h plugins/lv2/lv2_instance.cpp)
  target_link_libraries(naar_plugins PRIVATE naar_lilv)
  target_compile_definitions(naar_plugins PUBLIC NAAR_WITH_LV2=1)
endif()

# Fontes do VST3 SDK que o SDK manda o host compilar (Module no Windows,
# PlugProvider, MemoryStream). Código de terceiros: sem as regras do NAAR.
add_library(naar_vst3_hosting STATIC ${NAAR_VST3_HOSTING_SOURCES})
target_link_libraries(naar_vst3_hosting PUBLIC vst3::sdk_hosting)
target_compile_definitions(naar_vst3_hosting PRIVATE UNICODE _UNICODE NOMINMAX)
target_compile_options(naar_vst3_hosting PRIVATE /W0 /utf-8)
# module_win32.cpp é C++17 (u8string muda de tipo no C++20), como no build do SDK.
set_target_properties(naar_vst3_hosting PROPERTIES CXX_STANDARD 17)

# --- scanner: cache de plugins e naar-scan.exe ------------------------------
add_library(naar_scanner STATIC
  scanner/plugin_cache.h scanner/plugin_cache.cpp
  scanner/scanner.h scanner/scanner.cpp)
target_link_libraries(naar_scanner PUBLIC naar_plugins naar_platform naar_ofx
  PRIVATE yyjson::yyjson)
naar_target_defaults(naar_scanner)

# Com o manifesto do NAAR: página de código UTF-8, para o lilv abrir pacotes
# LV2 em caminhos com acento.
add_executable(naar-scan scanner/scan_main.cpp app/naar.manifest)
target_link_libraries(naar-scan PRIVATE naar_scanner naar_plugins naar_platform)
naar_target_defaults(naar-scan)
naar_version_info(naar-scan 2)

# --- sandbox: plugins isolados em naar-plughost.exe (seção 6) ---------------
# Janela do editor de um plugin: usada pelo NAAR e pelo naar-plughost.exe.
add_library(naar_plugin_window STATIC ui/plugin_editor_window.h ui/plugin_editor_window.cpp)
target_link_libraries(naar_plugin_window PUBLIC naar_plugins naar_core PRIVATE dwmapi)
naar_target_defaults(naar_plugin_window)

add_library(naar_sandbox STATIC
  sandbox/protocol.h
  sandbox/sandboxed_instance.h sandbox/sandboxed_instance.cpp)
target_link_libraries(naar_sandbox PUBLIC naar_plugins naar_platform naar_ipc)
naar_target_defaults(naar_sandbox)

add_executable(naar-plughost sandbox/plughost_main.cpp app/naar.manifest)
target_link_libraries(naar-plughost PRIVATE naar_sandbox naar_plugin_window naar_plugins
  naar_platform avrt ole32)
naar_target_defaults(naar-plughost)
naar_version_info(naar-plughost 3)

# --- ofx: host OpenFX (etapa 8, seção 8) --------------------------------------
add_library(naar_ofx STATIC
  ofx/properties.h ofx/properties.cpp
  ofx/objects.h ofx/params.cpp
  ofx/instance.h ofx/effect.cpp
  ofx/plugin.h ofx/plugin.cpp
  ofx/suites.cpp
  ofx/gl.h ofx/gl.cpp ofx/overlay.h ofx/overlay.cpp
  ofx/isolated_protocol.h ofx/isolated_protocol.cpp
  ofx/isolated.h ofx/isolated.cpp
  ofx/host.h ofx/host.cpp)
# Só os tipos de video/effects.h (cabeçalho): o naar-scan.exe não leva o vídeo.
target_link_libraries(naar_ofx PUBLIC naar_core naar_ipc
  PRIVATE unofficial::openfx::OpenFx opengl32)
naar_target_defaults(naar_ofx)

# Ponte de 32 bits (etapa 9, D-107): o build x86 (NAAR_BRIDGE_ONLY, chamado
# pelo principal em cmake/Bridge32.cmake) para aqui, com o naar-scan32.exe e o
# naar-plughost32.exe. O resto do NAAR é só de 64 bits.
if(NAAR_BRIDGE_ONLY)
  set_target_properties(naar-scan PROPERTIES OUTPUT_NAME naar-scan32)
  set_target_properties(naar-plughost PROPERTIES OUTPUT_NAME naar-plughost32)
  add_custom_target(naar_bridge DEPENDS naar-scan naar-plughost)
  return()
endif()

# naar-ofxhost.exe: um efeito OFX isolado por processo (etapa 9).
add_executable(naar-ofxhost ofx/ofxhost_main.cpp app/naar.manifest)
target_link_libraries(naar-ofxhost PRIVATE naar_ofx naar_ipc naar_platform ole32)
naar_target_defaults(naar-ofxhost)
naar_version_info(naar-ofxhost 4)

# --- audio: motor, grafo, streaming de disco e leitura de mídia -------------
add_library(naar_audio STATIC
  audio/media_reader.h audio/media_reader.cpp
  audio/clip_stream.h
  audio/disk_streamer.h audio/disk_streamer.cpp
  audio/graph.h
  audio/graph_builder.h audio/graph_builder.cpp
  audio/worker_pool.h audio/worker_pool.cpp
  audio/record_session.h audio/recorder.h audio/recorder.cpp
  audio/engine.h audio/engine.cpp)
target_include_directories(naar_audio SYSTEM PRIVATE ${FFMPEG_INCLUDE_DIRS})
target_link_directories(naar_audio PUBLIC ${FFMPEG_LIBRARY_DIRS})
target_link_libraries(naar_audio PUBLIC naar_core naar_model naar_plugins naar_platform
  PRIVATE ${FFMPEG_LIBRARIES} synchronization)
naar_target_defaults(naar_audio)

# --- video: decodificação, cache de quadros e preview (etapa 6) -------------
add_library(naar_video STATIC
  video/frame_converter.h video/frame_converter.cpp
  video/frame_cache.h video/frame_cache.cpp
  video/video_decoder.h video/video_decoder.cpp
  video/video_timeline.h video/video_timeline.cpp
  video/compositor.h video/compositor.cpp
  video/effects.h
  video/layer_processor.h video/layer_processor.cpp
  video/video_player.h video/video_player.cpp
  video/proxy.h video/proxy.cpp
  video/thumbnails.h video/thumbnails.cpp)
target_include_directories(naar_video SYSTEM PRIVATE ${FFMPEG_INCLUDE_DIRS})
target_link_directories(naar_video PUBLIC ${FFMPEG_LIBRARY_DIRS})
target_link_libraries(naar_video PUBLIC naar_core naar_platform
  PRIVATE ${FFMPEG_LIBRARIES} d3dcompiler)
naar_target_defaults(naar_video)

# --- render: exportação offline de áudio e vídeo (etapa 7) ------------------
add_library(naar_render STATIC
  render/presets.h render/presets.cpp
  render/encoders.h render/encoders.cpp
  render/media_writer.h render/media_writer.cpp
  render/timeline.h render/timeline.cpp
  render/video_renderer.h render/video_renderer.cpp
  render/exporter.h render/exporter.cpp)
target_include_directories(naar_render SYSTEM PRIVATE ${FFMPEG_INCLUDE_DIRS})
target_link_directories(naar_render PUBLIC ${FFMPEG_LIBRARY_DIRS})
target_link_libraries(naar_render PUBLIC naar_audio naar_video naar_platform
  PRIVATE ${FFMPEG_LIBRARIES} d3dcompiler)
naar_target_defaults(naar_render)

# --- ui ---------------------------------------------------------------------
add_library(naar_ui STATIC ui/app.h ui/app.cpp)
target_link_libraries(naar_ui PUBLIC naar_core imgui::imgui)
naar_target_defaults(naar_ui)

# Partes da interface que dependem do Windows, do áudio e dos plugins.
add_library(naar_studio STATIC
  ui/computer_keyboard.h
  ui/settings.h ui/settings.cpp
  ui/project_io.h ui/project_io.cpp
  ui/peaks.h ui/peaks.cpp
  ui/session.h ui/session.cpp
  ui/audio_controller.h ui/audio_controller.cpp
  ui/editor_state.h ui/editor_state.cpp
  ui/shortcuts.h ui/shortcuts.cpp
  ui/edit_actions.h ui/edit_actions.cpp
  ui/timeline.h ui/timeline.cpp
  ui/live_control.h
  ui/mixer.h ui/mixer.cpp
  ui/note_editor.h ui/note_editor.cpp
  ui/inspector.h ui/inspector.cpp
  ui/generic_editor.h ui/generic_editor.cpp
  ui/browser.h ui/browser.cpp
  ui/transport_bar.h ui/transport_bar.cpp
  ui/video_preview.h ui/video_preview.cpp
  ui/video_inspector.h ui/video_inspector.cpp
  ui/bench.h ui/bench.cpp
  ui/soak.h ui/soak.cpp
  ui/export_cli.h ui/export_cli.cpp
  ui/export_dialog.h ui/export_dialog.cpp
  ui/studio.h ui/studio.cpp)
target_link_libraries(naar_studio
  PUBLIC naar_audio naar_video naar_render naar_scanner naar_ofx naar_plugins naar_platform
  naar_sandbox naar_plugin_window imgui::imgui
  PRIVATE yyjson::yyjson dwmapi)
naar_target_defaults(naar_studio)

# --- naar.exe ---------------------------------------------------------------
add_executable(naar WIN32
  app/main.cpp
  app/naar.manifest
  platform/win/main_window.h platform/win/main_window.cpp)
target_link_libraries(naar PRIVATE naar_rtcheck naar_core naar_platform naar_ui naar_studio
  imgui::imgui dwmapi)
# naar-scan.exe, naar-plughost.exe e naar-ofxhost.exe ficam ao lado de naar.exe
# (mesma pasta de saída); a ponte de 32 bits é copiada para lá também.
add_dependencies(naar naar-scan naar-plughost naar-ofxhost)
if(TARGET naar_bridge32)
  add_dependencies(naar naar_bridge32)
endif()
naar_version_info(naar 1)
# dbghelp.dll só é carregada quando um minidump precisa ser gravado; avrt.dll
# (MMCSS), winmm.dll (entradas MIDI) e ksuser.dll (Kernel Streaming) só quando
# o áudio liga.
target_link_options(naar PRIVATE /DELAYLOAD:dbghelp.dll /DELAYLOAD:avrt.dll /DELAYLOAD:winmm.dll
  /DELAYLOAD:ksuser.dll)
naar_target_defaults(naar)
