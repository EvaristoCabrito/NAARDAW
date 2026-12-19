#include "gen_media/media_check.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
}

#include <windows.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <format>
#include <fstream>
#include <vector>

#include "core/time.h"
#include "platform/win/paths.h"

namespace naar::testmedia {
namespace {

using Microsoft::WRL::ComPtr;

std::string averror(int code) {
  std::array<char, AV_ERROR_MAX_STRING_SIZE> buf{};
  av_strerror(code, buf.data(), buf.size());
  return std::string(buf.data());
}

AVCodecContext* openDecoder(const AVStream* st, std::string* error) {
  const AVCodec* codec = avcodec_find_decoder(st->codecpar->codec_id);
  AVCodecContext* ctx = codec != nullptr ? avcodec_alloc_context3(codec) : nullptr;
  if (ctx == nullptr || avcodec_parameters_to_context(ctx, st->codecpar) < 0) {
    *error = "sem decodificador";
    avcodec_free_context(&ctx);
    return nullptr;
  }
  ctx->thread_count = 0;
  ctx->pkt_timebase = st->time_base;
  const int rc = avcodec_open2(ctx, codec, nullptr);
  if (rc < 0) {
    *error = averror(rc);
    avcodec_free_context(&ctx);
  }
  return ctx;
}

// Brilho médio (0 a 1) da luma NV12 de um quadro, numa grade de 8 em 8.
bool lumaOf(IMFSample* sample, int width, int height, double t, std::ofstream& csv) {
  ComPtr<IMFMediaBuffer> buffer;
  if (FAILED(sample->ConvertToContiguousBuffer(&buffer))) {
    return false;
  }
  ComPtr<IMF2DBuffer> buffer2d;
  BYTE* data = nullptr;
  LONG pitch = 0;
  DWORD bytes = 0;
  const bool is2d = SUCCEEDED(buffer.As(&buffer2d)) && SUCCEEDED(buffer2d->Lock2D(&data, &pitch));
  if (!is2d) {
    if (FAILED(buffer->Lock(&data, nullptr, &bytes))) {
      return false;
    }
    pitch = width;
  }
  double sum = 0.0;
  std::int64_t count = 0;
  for (int y = 0; y < height; y += 8) {
    const BYTE* row = data + static_cast<std::ptrdiff_t>(y) * pitch;
    for (int x = 0; x < width; x += 8) {
      sum += row[x];
      ++count;
    }
  }
  if (is2d) {
    buffer2d->Unlock2D();
  } else {
    buffer->Unlock();
  }
  csv << std::format("{:.9f},{:.5f}\n", t,
                     count > 0 ? sum / (255.0 * static_cast<double>(count)) : 0.0);
  return true;
}

// Tamanho e taxa do vídeo decodificado. A área visível vale mais que o
// tamanho do buffer (HEVC 1080p vem em buffers de 1088 linhas).
void readVideoType(IMFSourceReader* reader, PlaybackCheck* out, Rational* fps) {
  ComPtr<IMFMediaType> current;
  if (FAILED(reader->GetCurrentMediaType(static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM),
                                         &current))) {
    return;
  }
  UINT32 w = 0;
  UINT32 h = 0;
  MFGetAttributeSize(current.Get(), MF_MT_FRAME_SIZE, &w, &h);
  out->width = static_cast<int>(w);
  out->height = static_cast<int>(h);
  for (const GUID& key : {MF_MT_MINIMUM_DISPLAY_APERTURE, MF_MT_GEOMETRIC_APERTURE}) {
    MFVideoArea area{};
    if (SUCCEEDED(current->GetBlob(key, reinterpret_cast<UINT8*>(&area), sizeof(area), nullptr))) {
      out->width = static_cast<int>(area.Area.cx);
      out->height = static_cast<int>(area.Area.cy);
      break;
    }
  }
  UINT32 num = 0;
  UINT32 den = 0;
  MFGetAttributeRatio(current.Get(), MF_MT_FRAME_RATE, &num, &den);
  *fps = {static_cast<std::int64_t>(num), static_cast<std::int64_t>(den)};
}

}  // namespace

bool analyze(const std::filesystem::path& file, const std::filesystem::path& outPrefix,
             std::string* error) {
  AVFormatContext* fmt = nullptr;
  const std::string name = platform::toUtf8(file.wstring());
  int rc = avformat_open_input(&fmt, name.c_str(), nullptr, nullptr);
  if (rc < 0) {
    *error = std::format("não abriu: {}", averror(rc));
    return false;
  }
  avformat_find_stream_info(fmt, nullptr);
  const int vi = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
  const int ai = av_find_best_stream(fmt, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
  AVCodecContext* video = vi >= 0 ? openDecoder(fmt->streams[vi], error) : nullptr;
  AVCodecContext* audio = ai >= 0 ? openDecoder(fmt->streams[ai], error) : nullptr;
  bool ok = (vi < 0 || video != nullptr) && (ai < 0 || audio != nullptr);
  SwsContext* sws = nullptr;
  SwrContext* swr = nullptr;
  AVPacket* packet = av_packet_alloc();
  AVFrame* frame = av_frame_alloc();
  std::ofstream csv(std::filesystem::path(outPrefix.native() + L"_video.csv"));
  std::ofstream pcm(std::filesystem::path(outPrefix.native() + L"_audio.f32"), std::ios::binary);
  csv << "tempo,brilho\n";
  constexpr int kW = 64;
  constexpr int kH = 36;
  std::vector<std::uint8_t> gray(static_cast<std::size_t>(kW) * kH);
  std::vector<float> mono;
  std::int64_t videoFrames = 0;
  double audioStart = -1.0;
  if (audio != nullptr) {
    AVChannelLayout layout = AV_CHANNEL_LAYOUT_MONO;
    rc = swr_alloc_set_opts2(&swr, &layout, AV_SAMPLE_FMT_FLT, audio->sample_rate,
                             &audio->ch_layout, audio->sample_fmt, audio->sample_rate, 0, nullptr);
    ok = ok && rc >= 0 && swr_init(swr) >= 0;
  }
  const auto takeFrames = [&](AVCodecContext* ctx, int index) {
    const AVStream* st = fmt->streams[index];
    while (avcodec_receive_frame(ctx, frame) >= 0) {
      const std::int64_t ts = frame->best_effort_timestamp;
      const double t =
          ts == AV_NOPTS_VALUE ? -1.0 : static_cast<double>(ts) * av_q2d(st->time_base);
      if (ctx == video) {
        sws = sws_getCachedContext(sws, frame->width, frame->height,
                                   static_cast<AVPixelFormat>(frame->format), kW, kH,
                                   AV_PIX_FMT_GRAY8, SWS_AREA, nullptr, nullptr, nullptr);
        std::uint8_t* dst[4] = {gray.data(), nullptr, nullptr, nullptr};
        const int dstStride[4] = {kW, 0, 0, 0};
        sws_scale(sws, frame->data, frame->linesize, 0, frame->height, dst, dstStride);
        double sum = 0.0;
        for (const std::uint8_t g : gray) {
          sum += g;
        }
        csv << std::format("{:.9f},{:.5f}\n", t, sum / (255.0 * static_cast<double>(gray.size())));
        ++videoFrames;
      } else {
        if (audioStart < 0.0) {
          audioStart = t;
        }
        mono.resize(static_cast<std::size_t>(frame->nb_samples) + 256);
        auto* out = reinterpret_cast<std::uint8_t*>(mono.data());
        const int n =
            swr_convert(swr, &out, static_cast<int>(mono.size()),
                        const_cast<const std::uint8_t**>(frame->extended_data), frame->nb_samples);
        if (n > 0) {
          pcm.write(reinterpret_cast<const char*>(mono.data()),
                    static_cast<std::streamsize>(n) * 4);
        }
      }
      av_frame_unref(frame);
    }
  };
  while (ok && av_read_frame(fmt, packet) >= 0) {
    AVCodecContext* ctx = packet->stream_index == vi   ? video
                          : packet->stream_index == ai ? audio
                                                       : nullptr;
    if (ctx != nullptr && avcodec_send_packet(ctx, packet) >= 0) {
      takeFrames(ctx, packet->stream_index);
    }
    av_packet_unref(packet);
  }
  for (AVCodecContext* ctx : {video, audio}) {
    if (ok && ctx != nullptr) {
      avcodec_send_packet(ctx, nullptr);
      takeFrames(ctx, ctx == video ? vi : ai);
    }
  }
  if (ok) {
    Rational fps{0, 1};
    if (vi >= 0) {
      fps = {fmt->streams[vi]->avg_frame_rate.num, fmt->streams[vi]->avg_frame_rate.den};
    }
    std::ofstream info(std::filesystem::path(outPrefix.native() + L"_info.json"));
    info << std::format(
        "{{\"sample_rate\": {}, \"audio_start\": {:.9f}, \"video_frames\": {}, "
        "\"fps_num\": {}, \"fps_den\": {}}}\n",
        audio != nullptr ? audio->sample_rate : 0, audioStart < 0.0 ? 0.0 : audioStart, videoFrames,
        fps.num, fps.den);
  }
  sws_freeContext(sws);
  swr_free(&swr);
  av_frame_free(&frame);
  av_packet_free(&packet);
  avcodec_free_context(&video);
  avcodec_free_context(&audio);
  avformat_close_input(&fmt);
  return ok;
}

bool openWithMediaFoundation(const std::filesystem::path& file,
                             const std::filesystem::path& outPrefix, PlaybackCheck* out,
                             std::string* error) {
  const bool dump = !outPrefix.empty();
  std::ofstream csv;
  std::ofstream pcm;
  if (dump) {
    csv.open(std::filesystem::path(outPrefix.native() + L"_video.csv"));
    pcm.open(std::filesystem::path(outPrefix.native() + L"_audio.f32"), std::ios::binary);
    csv << "tempo,brilho\n";
  }
  double audioStart = -1.0;
  Rational fps{0, 1};
  std::vector<float> mono;
  if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) {
    *error = "COM não iniciou";
    return false;
  }
  if (FAILED(MFStartup(MF_VERSION))) {
    *error = "Media Foundation não iniciou";
    out->unavailable = true;
    CoUninitialize();
    return false;
  }
  bool ok = false;
  {
    ComPtr<IMFSourceReader> reader;
    HRESULT hr = MFCreateSourceReaderFromURL(file.c_str(), nullptr, &reader);
    if (FAILED(hr)) {
      *error = std::format("o Media Foundation não abriu o arquivo (0x{:08X})",
                           static_cast<unsigned>(hr));
    } else {
      constexpr auto kVideo = static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM);
      constexpr auto kAudio = static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM);
      reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE);
      bool hasVideo = false;
      bool hasAudio = false;
      ComPtr<IMFMediaType> native;
      ok = true;
      if (SUCCEEDED(reader->GetNativeMediaType(kVideo, 0, &native))) {
        ComPtr<IMFMediaType> type;
        MFCreateMediaType(&type);
        type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
        hr = reader->SetCurrentMediaType(kVideo, nullptr, type.Get());
        if (FAILED(hr)) {
          *error =
              std::format("o Windows não decodifica o vídeo (0x{:08X})", static_cast<unsigned>(hr));
          ok = false;
        } else {
          reader->SetStreamSelection(kVideo, TRUE);
          hasVideo = true;
          readVideoType(reader.Get(), out, &fps);
        }
      }
      native.Reset();
      if (ok && SUCCEEDED(reader->GetNativeMediaType(kAudio, 0, &native))) {
        ComPtr<IMFMediaType> type;
        MFCreateMediaType(&type);
        type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
        type->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_Float);
        hr = reader->SetCurrentMediaType(kAudio, nullptr, type.Get());
        if (FAILED(hr)) {
          *error =
              std::format("o Windows não decodifica o áudio (0x{:08X})", static_cast<unsigned>(hr));
          ok = false;
        } else {
          reader->SetStreamSelection(kAudio, TRUE);
          hasAudio = true;
          ComPtr<IMFMediaType> current;
          if (SUCCEEDED(reader->GetCurrentMediaType(kAudio, &current))) {
            out->sampleRate = static_cast<int>(
                MFGetAttributeUINT32(current.Get(), MF_MT_AUDIO_SAMPLES_PER_SECOND, 0));
          }
        }
      }
      PROPVARIANT duration;
      PropVariantInit(&duration);
      if (SUCCEEDED(reader->GetPresentationAttribute(
              static_cast<DWORD>(MF_SOURCE_READER_MEDIASOURCE), MF_PD_DURATION, &duration))) {
        out->durationSeconds = static_cast<double>(duration.uhVal.QuadPart) / 1e7;
      }
      PropVariantClear(&duration);
      bool videoDone = !hasVideo;
      bool audioDone = !hasAudio;
      if (ok && videoDone && audioDone) {
        *error = "nenhum fluxo de áudio ou vídeo";
        ok = false;
      }
      while (ok && !(videoDone && audioDone)) {
        DWORD stream = 0;
        DWORD flags = 0;
        LONGLONG ts = 0;
        ComPtr<IMFSample> sample;
        hr = reader->ReadSample(static_cast<DWORD>(MF_SOURCE_READER_ANY_STREAM), 0, &stream, &flags,
                                &ts, &sample);
        if (FAILED(hr) || (flags & MF_SOURCE_READERF_ERROR) != 0) {
          *error = std::format("erro ao decodificar (0x{:08X})", static_cast<unsigned>(hr));
          ok = false;
          break;
        }
        ComPtr<IMFMediaType> type;
        reader->GetCurrentMediaType(stream, &type);
        GUID major{};
        if (type != nullptr) {
          type->GetGUID(MF_MT_MAJOR_TYPE, &major);
        }
        const bool isVideo = major == MFMediaType_Video;
        if (isVideo && (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) != 0) {
          readVideoType(reader.Get(), out, &fps);  // o decodificador conhece a área visível
        }
        if ((flags & MF_SOURCE_READERF_ENDOFSTREAM) != 0) {
          (isVideo ? videoDone : audioDone) = true;
        }
        if (sample == nullptr) {
          continue;
        }
        const double t = static_cast<double>(ts) / 1e7;
        if (isVideo) {
          ++out->videoFrames;
          if (dump && !lumaOf(sample.Get(), out->width, out->height, t, csv)) {
            *error = "leitura do quadro decodificado";
            ok = false;
          }
        } else {
          ComPtr<IMFMediaBuffer> buffer;
          sample->ConvertToContiguousBuffer(&buffer);
          BYTE* data = nullptr;
          DWORD bytes = 0;
          const UINT32 channels =
              std::max<UINT32>(MFGetAttributeUINT32(type.Get(), MF_MT_AUDIO_NUM_CHANNELS, 2), 1);
          if (buffer != nullptr && SUCCEEDED(buffer->Lock(&data, nullptr, &bytes))) {
            const std::size_t n = bytes / (4 * channels);
            out->audioSamples += static_cast<std::int64_t>(n);
            if (dump) {
              if (audioStart < 0.0) {
                audioStart = t;
              }
              const auto* in = reinterpret_cast<const float*>(data);
              mono.resize(n);
              for (std::size_t i = 0; i < n; ++i) {
                float sum = 0.0f;
                for (UINT32 c = 0; c < channels; ++c) {
                  sum += in[i * channels + c];
                }
                mono[i] = sum / static_cast<float>(channels);
              }
              pcm.write(reinterpret_cast<const char*>(mono.data()),
                        static_cast<std::streamsize>(n) * 4);
            }
            buffer->Unlock();
          }
        }
      }
    }
  }
  MFShutdown();
  CoUninitialize();
  if (ok && dump) {
    std::ofstream info(std::filesystem::path(outPrefix.native() + L"_info.json"));
    info << std::format(
        "{{\"sample_rate\": {}, \"audio_start\": {:.9f}, \"video_frames\": {}, "
        "\"fps_num\": {}, \"fps_den\": {}}}\n",
        out->sampleRate, audioStart < 0.0 ? 0.0 : audioStart, out->videoFrames, fps.num, fps.den);
  }
  return ok;
}

}  // namespace naar::testmedia
