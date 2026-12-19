# Critério 4 da etapa 7: o arquivo exportado abre certo no VLC e no player do
# Windows (D-089).
#
# PLAYER=windows: decodifica cada arquivo inteiro pelo Media Foundation, o
# mesmo caminho do player do Windows (naar-gen-media abrir-mf), e confere o
# tamanho, os quadros e as amostras. Vale para o que o Windows decodifica:
# MP4 H.264, MP4 HEVC (se a extensão HEVC estiver instalada), WAV, FLAC e
# MP3. ProRes e DNxHR não têm decodificador no Windows: os masters são
# conferidos só no VLC.
#
# PLAYER=vlc: o VLC (NAAR_VLC ou a instalação padrão) toca cada arquivo com os
# demuxers e decodificadores dele, sem janela nem som: a saída de vídeo "yuv"
# grava cada quadro mostrado, cru, num arquivo, e a de áudio "afile" grava o
# som num WAV. Nenhum quadro pode ser descartado e o áudio precisa vir
# inteiro. Sem VLC, o teste é pulado (o CI instala o VLC).

file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")

set(vlc "")
if(PLAYER STREQUAL "vlc")
  if(DEFINED ENV{NAAR_VLC} AND EXISTS "$ENV{NAAR_VLC}")
    set(vlc "$ENV{NAAR_VLC}")
  else()
    foreach(dir "$ENV{ProgramFiles}" "$ENV{ProgramW6432}")
      if(dir AND EXISTS "${dir}/VideoLAN/VLC/vlc.exe")
        set(vlc "${dir}/VideoLAN/VLC/vlc.exe")
        break()
      endif()
    endforeach()
  endif()
  if(NOT vlc)
    message(STATUS "NAAR_SKIP: VLC não instalado (NAAR_VLC aponta para o vlc.exe)")
    return()
  endif()
  message(STATUS "VLC: ${vlc}")
endif()

if(PLAYER STREQUAL "windows")
  # Um Windows Server sem o recurso Media Foundation não tem o player.
  execute_process(COMMAND "${GEN_EXE}" abrir-mf "${WORK_DIR}/nada.wav"
    RESULT_VARIABLE rc OUTPUT_QUIET TIMEOUT 60)
  if(rc EQUAL 3)
    message(STATUS "NAAR_SKIP: esta máquina não tem o Media Foundation")
    return()
  endif()
endif()

# 5 s, sem cauda: 300 quadros a 60 qps e 240000 amostras a 48 kHz. No VLC,
# 2 s: os quadros crus de 1080p ocupam 3 MB cada.
if(PLAYER STREQUAL "vlc")
  set(seconds 2)
else()
  set(seconds 5)
endif()
math(EXPR frames "${seconds} * 60")
math(EXPR samples "${seconds} * 48000")

execute_process(COMMAND "${GEN_EXE}" video "${WORK_DIR}/fonte.mp4" --fps 60 --segundos ${seconds}
  RESULT_VARIABLE rc OUTPUT_QUIET TIMEOUT 120)
if(rc EQUAL 0)
  execute_process(COMMAND "${GEN_EXE}" projeto "${WORK_DIR}/fonte.mp4" "${WORK_DIR}/fonte.naar"
    RESULT_VARIABLE rc TIMEOUT 60)
endif()
if(NOT rc EQUAL 0)
  message(FATAL_ERROR "naar-gen-media terminou com ${rc}")
endif()


# Exporta; devolve o código em export_rc.
function(export_file preset file)
  execute_process(
    COMMAND "${NAAR_EXE}" --export "${WORK_DIR}/fonte.naar" --preset ${preset}
      --out "${WORK_DIR}/${file}" --tail 0 --data-dir "${WORK_DIR}/dados" ${ARGN}
    RESULT_VARIABLE rc TIMEOUT 600)
  set(export_rc ${rc} PARENT_SCOPE)
endfunction()

# Amostras de um áudio decodificado: o arquivo pode ter o atraso do codificador
# (AAC 1024, MP3 até 1105 + o enchimento do último quadro) quando o leitor não
# o desconta, nunca menos que o áudio exportado.
function(check_samples what got)
  math(EXPR extra "${got} - ${samples}")
  if(extra LESS 0 OR extra GREATER 4096)
    message(FATAL_ERROR "${what}: ${got} amostras (exportadas ${samples})")
  endif()
endfunction()

function(check_windows file video)
  execute_process(COMMAND "${GEN_EXE}" abrir-mf "${WORK_DIR}/${file}"
    RESULT_VARIABLE rc OUTPUT_VARIABLE json TIMEOUT 300)
  message(STATUS "${file}: ${json}")
  if(NOT rc EQUAL 0)
    message(FATAL_ERROR "o Media Foundation não tocou ${file}")
  endif()
  string(JSON got_frames GET "${json}" video_frames)
  string(JSON got_samples GET "${json}" audio_samples)
  string(JSON rate GET "${json}" sample_rate)
  if(NOT rate EQUAL 48000)
    message(FATAL_ERROR "${file}: áudio a ${rate} Hz")
  endif()
  check_samples("${file}" ${got_samples})
  if(video)
    string(JSON w GET "${json}" width)
    string(JSON h GET "${json}" height)
    if(NOT got_frames EQUAL frames OR NOT w EQUAL 1920 OR NOT h EQUAL 1080)
      message(FATAL_ERROR "${file}: ${got_frames} quadros ${w}x${h} (esperados ${frames} 1920x1080)")
    endif()
  endif()
endfunction()

function(check_vlc file video)
  file(TO_NATIVE_PATH "${WORK_DIR}/${file}" input)
  set(wav "${WORK_DIR}/vlc_${file}.wav")
  set(raw "${WORK_DIR}/vlc_${file}.yuv")
  file(TO_NATIVE_PATH "${wav}" wav_native)
  file(TO_NATIVE_PATH "${raw}" raw_native)
  if(video)
    set(vout --vout=yuv "--yuv-file=${raw_native}" --yuv-chroma=I420 --no-drop-late-frames
      --no-skip-frames)
  else()
    set(vout --no-video)
  endif()
  execute_process(
    COMMAND "${vlc}" -I dummy --dummy-quiet --no-repeat --no-loop --play-and-exit
      --no-video-title-show ${vout} --aout=afile "--audiofile-file=${wav_native}"
      --audiofile-format=float32 --audiofile-channels=2 "${input}"
    RESULT_VARIABLE rc TIMEOUT 300)
  if(NOT rc EQUAL 0 OR NOT EXISTS "${wav}")
    message(FATAL_ERROR "o VLC não tocou ${file} (${rc})")
  endif()
  # O WAV do VLC pelo FFmpeg: amostras por canal.
  execute_process(COMMAND "${GEN_EXE}" analisar "${wav}" "${WORK_DIR}/vlc_${file}"
    RESULT_VARIABLE rc TIMEOUT 300)
  if(NOT rc EQUAL 0)
    message(FATAL_ERROR "o áudio que o VLC tocou de ${file} não abriu")
  endif()
  file(SIZE "${WORK_DIR}/vlc_${file}_audio.f32" bytes)
  math(EXPR got_samples "${bytes} / 4")
  set(got_frames 0)
  if(video)
    if(NOT EXISTS "${raw}")
      message(FATAL_ERROR "o VLC não mostrou nenhum quadro de ${file}")
    endif()
    file(SIZE "${raw}" raw_bytes)
    file(READ "${raw}" head LIMIT 32 HEX)
    file(READ "${raw}" header LIMIT 256)
    file(REMOVE "${raw}")
    # O VLC escreve uma linha de cabeçalho ("I420 W1920 H1080 F60:1 ...", ou
    # "YUV4MPEG2 W1920 ...") e "FRAME\n" antes de cada quadro. Sem cabeçalho,
    # quadros crus. A altura confere com a exportada; o tamanho, também.
    set(skip 0)
    set(per_frame 0)
    set(heights 1080 1088)
    if(header MATCHES "^([^\n]* )?W([0-9]+) H([0-9]+)[^\n]*\n")
      if(NOT CMAKE_MATCH_2 EQUAL 1920 OR NOT CMAKE_MATCH_3 EQUAL 1080)
        message(FATAL_ERROR "${file} no VLC: ${CMAKE_MATCH_2}x${CMAKE_MATCH_3} (exportado 1920x1080)")
      endif()
      string(FIND "${header}" "\n" skip)
      math(EXPR skip "${skip} + 1")
      set(per_frame 6)
      set(heights 1080)
    endif()
    set(got_frames -1)
    foreach(height IN LISTS heights)
      math(EXPR frame_bytes "1920 * ${height} * 3 / 2 + ${per_frame}")
      math(EXPR rest "(${raw_bytes} - ${skip}) % ${frame_bytes}")
      if(rest EQUAL 0)
        math(EXPR got_frames "(${raw_bytes} - ${skip}) / ${frame_bytes}")
        break()
      endif()
    endforeach()
    if(got_frames LESS 0)
      message(FATAL_ERROR "${file} no VLC: ${raw_bytes} bytes de quadros, que não fecham com "
        "1920x1080 nem 1920x1088 em I420 (início: ${head})")
    endif()
  endif()
  message(STATUS "${file} no VLC: ${got_frames} quadros, ${got_samples} amostras")
  # O VLC desconta o atraso do codificador pela lista de edição ou não. Ele
  # toca em tempo real e pode descartar um bloco do áudio (no CI, 788
  # amostras do H.264); mais que um bloco de AAC (1024) não falta. A contagem
  # exata é a do FFmpeg (export_sync) e a do Media Foundation.
  math(EXPR extra "${got_samples} - ${samples}")
  if(extra LESS -1024 OR extra GREATER 4096)
    message(FATAL_ERROR "${file} no VLC: ${got_samples} amostras (exportadas ${samples})")
  endif()
  if(video AND NOT got_frames EQUAL frames)
    message(FATAL_ERROR "${file} no VLC: ${got_frames} quadros (esperados ${frames})")
  endif()
endfunction()

# preset arquivo vídeo? windows?
set(cases
  "web-h264|web_h264.mp4|1|1"
  "web-hevc|web_hevc.mp4|1|1"
  "master-prores|prores.mov|1|0"
  "master-dnxhr|dnxhr.mov|1|0"
  "wav|audio.wav|0|1"
  "flac|audio.flac|0|1"
  "mp3|audio.mp3|0|1")
foreach(c IN LISTS cases)
  string(REPLACE "|" ";" c "${c}")
  list(GET c 0 preset)
  list(GET c 1 file)
  list(GET c 2 video)
  list(GET c 3 windows)
  if(PLAYER STREQUAL "windows" AND NOT windows)
    continue()
  endif()
  export_file(${preset} ${file})
  if(export_rc EQUAL 6)
    message(STATUS "sem codificador para ${preset} nesta máquina: não conferido")
    continue()
  elseif(NOT export_rc EQUAL 0)
    message(FATAL_ERROR "exportação ${preset} terminou com ${export_rc}")
  endif()
  if(PLAYER STREQUAL "windows")
    if(preset STREQUAL "web-hevc")
      # Sem a extensão HEVC (loja da Microsoft) o Windows não decodifica HEVC.
      execute_process(COMMAND "${GEN_EXE}" abrir-mf "${WORK_DIR}/${file}"
        OUTPUT_VARIABLE json TIMEOUT 300)
      if(json MATCHES "0xC00D5212")
        message(STATUS "Windows sem a extensão HEVC: ${file} não conferido")
        continue()
      endif()
    endif()
    check_windows(${file} ${video})
  else()
    check_vlc(${file} ${video})
  endif()
endforeach()
