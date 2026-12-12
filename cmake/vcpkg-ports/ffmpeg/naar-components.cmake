# Lista fechada de componentes do FFmpeg do NAAR (seção 2 da especificação).
# Tudo começa desligado (--disable-everything) e só o que está aqui é ligado.
# Cada etapa acrescenta só o que usa; cada mudança vai para docs/DECISOES.md.
#
# Etapa 2: leitura de áudio (WAV/PCM, FLAC, MP3, AAC, Opus, Vorbis) e, para o
# gerador de mídia de teste, codificação PCM e FLAC em WAV e FLAC.

set(NAAR_FFMPEG_DECODERS
    pcm_u8 pcm_s16le pcm_s16be pcm_s24le pcm_s24be pcm_s32le pcm_s32be
    pcm_f32le pcm_f32be pcm_f64le pcm_f64be
    flac mp3float mp3 aac opus vorbis)

set(NAAR_FFMPEG_DEMUXERS wav w64 aiff flac mp3 aac mov ogg matroska)
set(NAAR_FFMPEG_PARSERS flac mpegaudio aac opus vorbis)
set(NAAR_FFMPEG_PROTOCOLS file)

set(NAAR_FFMPEG_ENCODERS pcm_s16le pcm_s24le pcm_f32le flac)
set(NAAR_FFMPEG_MUXERS wav flac)

set(NAAR_FFMPEG_OPTIONS " --disable-everything")
foreach(kind DECODER DEMUXER PARSER PROTOCOL ENCODER MUXER)
  string(TOLOWER "${kind}" flag)
  foreach(name IN LISTS NAAR_FFMPEG_${kind}S)
    string(APPEND NAAR_FFMPEG_OPTIONS " --enable-${flag}=${name}")
  endforeach()
endforeach()
