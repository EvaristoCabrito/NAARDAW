# --- core: nada além da biblioteca padrão -----------------------------------
add_library(naar_core STATIC
  core/time.h core/time.cpp
  core/spsc_queue.h core/mpsc_queue.h core/cpu_relax.h
  core/log.h core/log.cpp
  core/rt_check.h core/rt_check.cpp
  core/mutex.h
  core/profile.h)
target_include_directories(naar_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
naar_target_defaults(naar_core)
naar_no_rtti(naar_core)
if(NAAR_PROFILE)
  target_link_libraries(naar_core PUBLIC Tracy::TracyClient)
endif()

# Substituição de operator new/delete do verificador da thread de áudio.
# OBJECT: os objetos entram direto em cada executável, antes da CRT.
add_library(naar_rtcheck OBJECT core/rt_check_new.cpp)
target_link_libraries(naar_rtcheck PRIVATE naar_core)
naar_target_defaults(naar_rtcheck)

# --- platform/win -----------------------------------------------------------
add_library(naar_platform STATIC
  platform/win/paths.h platform/win/paths.cpp
  platform/win/crash.h platform/win/crash.cpp
  platform/win/rt_check_win.h platform/win/rt_check_win.cpp
  platform/win/process_stats.h platform/win/process_stats.cpp
  platform/win/d3d11_device.h platform/win/d3d11_device.cpp)
target_link_libraries(naar_platform PUBLIC naar_core d3d11 dxgi shell32 ole32 dbghelp delayimp)
naar_target_defaults(naar_platform)

# --- ui ---------------------------------------------------------------------
add_library(naar_ui STATIC ui/app.h ui/app.cpp)
target_link_libraries(naar_ui PUBLIC naar_core imgui::imgui)
naar_target_defaults(naar_ui)

# --- naar.exe ---------------------------------------------------------------
add_executable(naar WIN32
  app/main.cpp
  app/naar.manifest
  platform/win/main_window.h platform/win/main_window.cpp)
target_link_libraries(naar PRIVATE naar_rtcheck naar_core naar_platform naar_ui imgui::imgui dwmapi)
target_compile_definitions(naar PRIVATE NAAR_VERSION="${PROJECT_VERSION}")
# dbghelp.dll só é carregada quando um minidump precisa ser gravado.
target_link_options(naar PRIVATE /DELAYLOAD:dbghelp.dll)
naar_target_defaults(naar)
