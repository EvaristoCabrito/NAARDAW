# Lista fechada de componentes do FFmpeg do NAAR (seção 2 da especificação).
# Tudo começa desligado (--disable-everything) e só o que está aqui é ligado.
# Cada etapa acrescenta só o que usa; cada mudança vai para docs/DECISOES.md.
#
# Etapa 2: leitura de áudio (WAV/PCM, FLAC, MP3, AAC, Opus, Vorbis) e, para o
# gerador de mídia de teste, codificação PCM e FLAC em WAV e FLAC.
# Etapa 6: decodificação de vídeo da seção 2 (H.264, HEVC, VP9, AV1, ProRes,
# DNxHD, MJPEG, PNG), com D3D11VA para H.264, HEVC, VP9 e AV1 (o AV1 do
# FFmpeg só decodifica por hardware); para o gerador de mídia de teste,
# codificação MJPEG e ProRes e gravação em MP4/MOV (D-074).
# Etapa 7: os codificadores da exportação (seção 11): AAC, MP3 (libmp3lame),
# PCM 16/24/32f, FLAC, ProRes, DNxHR e H.264/HEVC por hardware (NVENC, AMF,
# QSV) ou pelo Media Foundation; gravação em MP3 (D-083).

set(NAAR_FFMPEG_DECODERS
    pcm_u8 pcm_s16le pcm_s16be pcm_s24le pcm_s24be pcm_s32le pcm_s32be
    pcm_f32le pcm_f32be pcm_f64le pcm_f64be
    flac mp3float mp3 aac opus vorbis
    h264 hevc vp9 av1 prores dnxhd mjpeg png)

set(NAAR_FFMPEG_DEMUXERS wav w64 aiff flac mp3 aac mov ogg matroska)
set(NAAR_FFMPEG_PARSERS flac mpegaudio aac opus vorbis h264 hevc vp9 av1 mjpeg png)
set(NAAR_FFMPEG_PROTOCOLS file)
set(NAAR_FFMPEG_HWACCELS
    h264_d3d11va h264_d3d11va2 hevc_d3d11va hevc_d3d11va2
    vp9_d3d11va vp9_d3d11va2 av1_d3d11va av1_d3d11va2)

set(NAAR_FFMPEG_ENCODERS pcm_s16le pcm_s24le pcm_f32le flac aac libmp3lame mjpeg prores_ks dnxhd
    h264_nvenc hevc_nvenc h264_amf hevc_amf h264_qsv hevc_qsv h264_mf hevc_mf)
set(NAAR_FFMPEG_MUXERS wav flac mov mp4 mp3)

set(NAAR_FFMPEG_OPTIONS " --disable-everything")
foreach(kind DECODER DEMUXER PARSER PROTOCOL HWACCEL ENCODER MUXER)
  string(TOLOWER "${kind}" flag)
  foreach(name IN LISTS NAAR_FFMPEG_${kind}S)
    string(APPEND NAAR_FFMPEG_OPTIONS " --enable-${flag}=${name}")
  endforeach()
endforeach()
