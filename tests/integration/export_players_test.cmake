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
# PLAYER=vlc: o VLC (NAAR_VLC ou a instalação padrão) converte cada arquivo,
# com os demuxers e decodificadores dele, para AVI (MJPEG + PCM) ou WAV, e o
# resultado precisa ter todos os quadros e o áudio inteiro. Sem VLC, o teste
# é pulado (o CI instala o VLC).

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

execute_process(COMMAND "${GEN_EXE}" video "${WORK_DIR}/fonte.mp4" --fps 60 --segundos 5
  RESULT_VARIABLE rc OUTPUT_QUIET TIMEOUT 120)
if(rc EQUAL 0)
  execute_process(COMMAND "${GEN_EXE}" projeto "${WORK_DIR}/fonte.mp4" "${WORK_DIR}/fonte.naar"
    RESULT_VARIABLE rc TIMEOUT 60)
endif()
if(NOT rc EQUAL 0)
  message(FATAL_ERROR "naar-gen-media terminou com ${rc}")
endif()

# 5 s, sem cauda: 300 quadros a 60 qps e 240000 amostras a 48 kHz.
set(frames 300)
set(samples 240000)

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
  if(video)
    set(out "${WORK_DIR}/vlc_${file}.avi")
    set(chain "#transcode{vcodec=MJPG,vb=4000,width=480,height=270,acodec=s16l,channels=2,samplerate=48000}:std{access=file,mux=avi,dst=${out}}")
  else()
    set(out "${WORK_DIR}/vlc_${file}.wav")
    set(chain "#transcode{acodec=s16l,channels=2,samplerate=48000}:std{access=file,mux=wav,dst=${out}}")
  endif()
  file(TO_NATIVE_PATH "${WORK_DIR}/${file}" input)
  execute_process(
    COMMAND "${vlc}" -I dummy --dummy-quiet --no-repeat --no-loop --no-sout-transcode-hurry-up
      "${input}" "--sout=${chain}" vlc://quit
    RESULT_VARIABLE rc TIMEOUT 300)
  if(NOT rc EQUAL 0 OR NOT EXISTS "${out}")
    message(FATAL_ERROR "o VLC não converteu ${file} (${rc})")
  endif()
  execute_process(COMMAND "${GEN_EXE}" analisar "${out}" "${WORK_DIR}/vlc_${file}"
    RESULT_VARIABLE rc TIMEOUT 300)
  if(NOT rc EQUAL 0)
    message(FATAL_ERROR "a saída do VLC para ${file} não abriu")
  endif()
  file(READ "${WORK_DIR}/vlc_${file}_info.json" info)
  file(SIZE "${WORK_DIR}/vlc_${file}_audio.f32" bytes)
  math(EXPR got_samples "${bytes} / 4")
  string(JSON got_frames GET "${info}" video_frames)
  message(STATUS "${file} no VLC: ${got_frames} quadros, ${got_samples} amostras")
  # O VLC pode descartar o atraso do codificador ou não; nunca falta áudio.
  math(EXPR extra "${got_samples} - ${samples}")
  if(extra LESS -64 OR extra GREATER 4096)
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
