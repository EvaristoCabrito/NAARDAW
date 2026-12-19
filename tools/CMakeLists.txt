# Ferramentas de desenvolvimento (não entram na instalação).

# Mídia de teste e projetos de benchmark (seções 12 e 15; D-041).
# Vídeos de teste (etapa 6, D-075): também usados pelos testes de vídeo.
add_library(naar_testmedia STATIC gen_media/h264_writer.h gen_media/h264_writer.cpp
  gen_media/video_media.h gen_media/video_media.cpp)
target_include_directories(naar_testmedia PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_include_directories(naar_testmedia SYSTEM PRIVATE ${FFMPEG_INCLUDE_DIRS})
target_link_directories(naar_testmedia PUBLIC ${FFMPEG_LIBRARY_DIRS})
target_link_libraries(naar_testmedia PUBLIC naar_core naar_platform PRIVATE ${FFMPEG_LIBRARIES})
naar_target_defaults(naar_testmedia)

add_executable(naar-gen-media gen_media/gen_media.cpp gen_media/media_check.h
  gen_media/media_check.cpp)
target_include_directories(naar-gen-media SYSTEM PRIVATE ${FFMPEG_INCLUDE_DIRS})
target_link_libraries(naar-gen-media PRIVATE naar_testmedia naar_audio naar_model naar_platform
  naar_plugins ${FFMPEG_LIBRARIES} mfplat mfreadwrite mfuuid)
naar_target_defaults(naar-gen-media)

# cmake --build --preset ... --target bench_media: gera tests/bench/media (cerca
# de 1,8 GB, fora do git) e regrava vazio.naar e audio32.naar.
add_custom_target(bench_media
  COMMAND naar-gen-media bench ${PROJECT_SOURCE_DIR}/tests/bench
  WORKING_DIRECTORY ${PROJECT_SOURCE_DIR}
  COMMENT "Gerando a mídia dos projetos de benchmark em tests/bench/media"
  VERBATIM)