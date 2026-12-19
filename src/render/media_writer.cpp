#include "render/media_writer.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/opt.h>
#include <libswscale/swscale.h>
}

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <format>
#include <vector>

#include "platform/win/paths.h"

namespace naar::render {
namespace {

std::string averror(int code) {
  std::array<char, AV_ERROR_MAX_STRING_SIZE> buf{};
  av_strerror(code, buf.data(), buf.size());
  return std::string(buf.data());
}

bool startsWith(const std::string& s, const char* prefix) {
  return s.rfind(prefix, 0) == 0;
}

// Formato da imagem que cada codificador recebe.
AVPixelFormat pixelFormatFor(const std::string& encoder) {
  if (encoder == "prores_ks") {
    return AV_PIX_FMT_YUV422P10LE;  // ProRes 422 HQ
  }
  if (encoder == "dnxhd") {
    return AV_PIX_FMT_YUV422P;  // DNxHR HQ (8 bits)
  }
  return AV_PIX_FMT_NV12;
}

AVSampleFormat sampleFormatFor(const std::string& encoder) {
  if (encoder == "pcm_s16le") {
    return AV_SAMPLE_FMT_S16;
  }
  if (encoder == "pcm_s24le" || encoder == "flac") {
    return AV_SAMPLE_FMT_S32;  // 24 bits nos bits de cima
  }
  if (encoder == "pcm_f32le") {
    return AV_SAMPLE_FMT_FLT;
  }
  return AV_SAMPLE_FMT_FLTP;  // aac, libmp3lame
}

// Opções de cada codificador de vídeo.
void videoOptions(const VideoStreamSpec& spec, AVDictionary** opts) {
  const std::string& e = spec.encoder;
  if (startsWith(e, "h264_nvenc") || startsWith(e, "hevc_nvenc")) {
    av_dict_set(opts, "preset", "p4", 0);
    av_dict_set(opts, "rc", "vbr", 0);
  } else if (e.ends_with("_amf")) {
    av_dict_set(opts, "rc", "vbr_peak", 0);
    av_dict_set(opts, "quality", "balanced", 0);
  } else if (e.ends_with("_qsv")) {
    av_dict_set(opts, "preset", "medium", 0);
  } else if (e.ends_with("_mf")) {
    av_dict_set(opts, "rate_control", "pc_vbr", 0);
  } else if (e == "prores_ks") {
    av_dict_set(opts, "profile", "hq", 0);
    av_dict_set(opts, "vendor", "apl0", 0);
  } else if (e == "dnxhd") {
    av_dict_set(opts, "profile", "dnxhr_hq", 0);
  }
}

// Gerador fixo do dither: a mesma exportação dá os mesmos bytes (seção 11).
struct DitherRng {
  std::uint32_t state = 0x9E3779B9u;
  float next() noexcept {  // [0, 1)
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return static_cast<float>(state >> 8) * (1.0f / 16777216.0f);
  }
};

}  // namespace

struct MediaWriter::Impl {
  AVFormatContext* fmt = nullptr;
  AVCodecContext* video = nullptr;
  AVCodecContext* audio = nullptr;
  AVStream* videoStream = nullptr;
  AVStream* audioStream = nullptr;
  AVFrame* frame = nullptr;
  AVFrame* audioFrame = nullptr;
  AVPacket* packet = nullptr;
  SwsContext* sws = nullptr;
  std::int64_t videoPts = 0;
  std::int64_t audioPts = 0;
  int audioFrameSize = 1024;
  bool dither = false;
  DitherRng rng;
  std::array<std::vector<float>, 2> pending;  // amostras que ainda não formaram um quadro
  bool headerWritten = false;

  ~Impl() {
    sws_freeContext(sws);
    av_packet_free(&packet);
    av_frame_free(&audioFrame);
    av_frame_free(&frame);
    avcodec_free_context(&video);
    avcodec_free_context(&audio);
    if (fmt != nullptr) {
      if (fmt->pb != nullptr) {
        avio_closep(&fmt->pb);
      }
      avformat_free_context(fmt);
    }
  }

  bool drain(AVCodecContext* ctx, AVStream* st, std::string* error) {
    for (;;) {
      const int rc = avcodec_receive_packet(ctx, packet);
      if (rc == AVERROR(EAGAIN) || rc == AVERROR_EOF) {
        return true;
      }
      if (rc < 0) {
        *error = std::format("codificação: {}", averror(rc));
        return false;
      }
      av_packet_rescale_ts(packet, ctx->time_base, st->time_base);
      packet->stream_index = st->index;
      const int w = av_interleaved_write_frame(fmt, packet);
      if (w < 0) {
        *error = std::format("gravação: {}", averror(w));
        return false;
      }
    }
  }

  bool openVideo(const VideoStreamSpec& spec, std::string* error) {
    const AVCodec* codec = avcodec_find_encoder_by_name(spec.encoder.c_str());
    if (codec == nullptr) {
      *error = std::format("codificador {} ausente", spec.encoder);
      return false;
    }
    video = avcodec_alloc_context3(codec);
    if (video == nullptr) {
      *error = "sem memória";
      return false;
    }
    video->width = spec.width;
    video->height = spec.height;
    video->pix_fmt = pixelFormatFor(spec.encoder);
    video->time_base =
        AVRational{static_cast<int>(spec.frameRate.den), static_cast<int>(spec.frameRate.num)};
    video->framerate =
        AVRational{static_cast<int>(spec.frameRate.num), static_cast<int>(spec.frameRate.den)};
    video->sample_aspect_ratio = AVRational{1, 1};
    video->color_primaries = AVCOL_PRI_BT709;
    video->color_trc = AVCOL_TRC_BT709;
    video->colorspace = AVCOL_SPC_BT709;
    video->color_range = AVCOL_RANGE_MPEG;
    video->thread_count = 0;
    if (spec.bitrateKbps > 0) {
      video->bit_rate = std::int64_t{spec.bitrateKbps} * 1000;
      video->rc_max_rate = video->bit_rate * 3 / 2;
      video->rc_buffer_size = static_cast<int>(video->bit_rate * 2);
      // Um quadro-chave a cada 2 segundos.
      video->gop_size = static_cast<int>(
          std::max<std::int64_t>(1, (2 * spec.frameRate.num + spec.frameRate.den / 2) /
                                        std::max<std::int64_t>(spec.frameRate.den, 1)));
    }
    if ((fmt->oformat->flags & AVFMT_GLOBALHEADER) != 0) {
      video->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    }
    AVDictionary* opts = nullptr;
    videoOptions(spec, &opts);
    const int rc = avcodec_open2(video, codec, &opts);
    av_dict_free(&opts);
    if (rc < 0) {
      *error = std::format("{} não abriu: {}", spec.encoder, averror(rc));
      return false;
    }
    videoStream = avformat_new_stream(fmt, nullptr);
    if (videoStream == nullptr ||
        avcodec_parameters_from_context(videoStream->codecpar, video) < 0) {
      *error = "fluxo de vídeo";
      return false;
    }
    videoStream->time_base = video->time_base;
    videoStream->avg_frame_rate = video->framerate;
    frame = av_frame_alloc();
    if (frame == nullptr) {
      *error = "sem memória";
      return false;
    }
    if (video->pix_fmt != AV_PIX_FMT_NV12) {
      // BGRA (R'G'B' cheio) para Y'CbCr BT.709 limitado, em várias threads.
      sws = sws_alloc_context();
      if (sws == nullptr) {
        *error = "sem memória";
        return false;
      }
      av_opt_set_int(sws, "srcw", spec.width, 0);
      av_opt_set_int(sws, "srch", spec.height, 0);
      av_opt_set_int(sws, "src_format", AV_PIX_FMT_BGRA, 0);
      av_opt_set_int(sws, "dstw", spec.width, 0);
      av_opt_set_int(sws, "dsth", spec.height, 0);
      av_opt_set_int(sws, "dst_format", video->pix_fmt, 0);
      av_opt_set_int(sws, "sws_flags", SWS_BILINEAR | SWS_ACCURATE_RND, 0);
      av_opt_set_int(sws, "threads", 0, 0);
      if (sws_init_context(sws, nullptr, nullptr) < 0) {
        *error = "conversão de cores";
        return false;
      }
      const int* coeffs = sws_getCoefficients(SWS_CS_ITU709);
      sws_setColorspaceDetails(sws, coeffs, 1, coeffs, 0, 0, 1 << 16, 1 << 16);
    }
    return true;
  }

  bool openAudio(const AudioStreamSpec& spec, std::string* error) {
    const AVCodec* codec = avcodec_find_encoder_by_name(spec.encoder.c_str());
    if (codec == nullptr) {
      *error = std::format("codificador {} ausente", spec.encoder);
      return false;
    }
    audio = avcodec_alloc_context3(codec);
    if (audio == nullptr) {
      *error = "sem memória";
      return false;
    }
    audio->sample_rate = spec.sampleRate;
    audio->sample_fmt = sampleFormatFor(spec.encoder);
    av_channel_layout_default(&audio->ch_layout, 2);
    audio->time_base = AVRational{1, spec.sampleRate};
    if (audio->sample_fmt == AV_SAMPLE_FMT_S32) {
      audio->bits_per_raw_sample = 24;
    }
    if (spec.bitrateKbps > 0) {
      audio->bit_rate = std::int64_t{spec.bitrateKbps} * 1000;
    }
    if ((fmt->oformat->flags & AVFMT_GLOBALHEADER) != 0) {
      audio->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    }
    const int rc = avcodec_open2(audio, codec, nullptr);
    if (rc < 0) {
      *error = std::format("{} não abriu: {}", spec.encoder, averror(rc));
      return false;
    }
    audioStream = avformat_new_stream(fmt, nullptr);
    if (audioStream == nullptr ||
        avcodec_parameters_from_context(audioStream->codecpar, audio) < 0) {
      *error = "fluxo de áudio";
      return false;
    }
    audioStream->time_base = audio->time_base;
    audioFrameSize = audio->frame_size > 0 ? audio->frame_size : 1024;
    dither = spec.dither && audio->sample_fmt == AV_SAMPLE_FMT_S16;
    audioFrame = av_frame_alloc();
    if (audioFrame == nullptr) {
      *error = "sem memória";
      return false;
    }
    return true;
  }

  // Manda `count` amostras de pending (count <= o que há) ao codificador.
  bool sendAudio(int count, std::string* error) {
    av_frame_unref(audioFrame);
    audioFrame->format = audio->sample_fmt;
    audioFrame->nb_samples = count;
    audioFrame->sample_rate = audio->sample_rate;
    av_channel_layout_copy(&audioFrame->ch_layout, &audio->ch_layout);
    int rc = av_frame_get_buffer(audioFrame, 0);
    if (rc < 0) {
      *error = averror(rc);
      return false;
    }
    const float* l = pending[0].data();
    const float* r = pending[1].data();
    switch (audio->sample_fmt) {
      case AV_SAMPLE_FMT_FLTP:
        std::copy_n(l, count, reinterpret_cast<float*>(audioFrame->data[0]));
        std::copy_n(r, count, reinterpret_cast<float*>(audioFrame->data[1]));
        break;
      case AV_SAMPLE_FMT_FLT: {
        auto* out = reinterpret_cast<float*>(audioFrame->data[0]);
        for (int i = 0; i < count; ++i) {
          out[2 * static_cast<std::size_t>(i)] = l[i];
          out[(2 * static_cast<std::size_t>(i)) + 1] = r[i];
        }
        break;
      }
      case AV_SAMPLE_FMT_S32: {
        auto* out = reinterpret_cast<std::int32_t*>(audioFrame->data[0]);
        const auto to24 = [](float s) {
          const auto v = static_cast<std::int32_t>(
              std::lround(static_cast<double>(std::clamp(s, -1.0f, 1.0f)) * 8388607.0));
          return static_cast<std::int32_t>(static_cast<std::uint32_t>(v) << 8);
        };
        for (int i = 0; i < count; ++i) {
          out[2 * static_cast<std::size_t>(i)] = to24(l[i]);
          out[(2 * static_cast<std::size_t>(i)) + 1] = to24(r[i]);
        }
        break;
      }
      case AV_SAMPLE_FMT_S16: {
        auto* out = reinterpret_cast<std::int16_t*>(audioFrame->data[0]);
        const auto to16 = [this](float s) {
          // TPDF: soma de duas uniformes, ±1 LSB.
          const float d = dither ? rng.next() + rng.next() - 1.0f : 0.0f;
          const long v = std::lround(static_cast<double>(s) * 32767.0 + d);
          return static_cast<std::int16_t>(std::clamp<long>(v, -32768, 32767));
        };
        for (int i = 0; i < count; ++i) {
          out[2 * static_cast<std::size_t>(i)] = to16(l[i]);
          out[(2 * static_cast<std::size_t>(i)) + 1] = to16(r[i]);
        }
        break;
      }
      default:
        *error = "formato de amostra inesperado";
        return false;
    }
    audioFrame->pts = audioPts;
    audioPts += count;
    for (auto& p : pending) {
      p.erase(p.begin(), p.begin() + count);
    }
    rc = avcodec_send_frame(audio, audioFrame);
    if (rc < 0) {
      *error = std::format("codificação do áudio: {}", averror(rc));
      return false;
    }
    return drain(audio, audioStream, error);
  }
};

MediaWriter::MediaWriter() = default;
MediaWriter::~MediaWriter() = default;

bool MediaWriter::open(const std::filesystem::path& file, const char* container,
                       const VideoStreamSpec* video, const AudioStreamSpec* audio, bool faststart,
                       std::string* error) {
  impl_ = std::make_unique<Impl>();
  Impl& m = *impl_;
  const std::string name = platform::toUtf8(file.wstring());
  int rc = avformat_alloc_output_context2(&m.fmt, nullptr, container, name.c_str());
  if (rc < 0 || m.fmt == nullptr) {
    *error = std::format("contêiner {}: {}", container, averror(rc));
    return false;
  }
  if ((video != nullptr && !m.openVideo(*video, error)) ||
      (audio != nullptr && !m.openAudio(*audio, error))) {
    return false;
  }
  m.packet = av_packet_alloc();
  if (m.packet == nullptr) {
    *error = "sem memória";
    return false;
  }
  rc = avio_open(&m.fmt->pb, name.c_str(), AVIO_FLAG_WRITE);
  if (rc < 0) {
    *error = std::format("não foi possível criar o arquivo: {}", averror(rc));
    return false;
  }
  AVDictionary* opts = nullptr;
  if (faststart) {
    av_dict_set(&opts, "movflags", "+faststart+negative_cts_offsets", 0);
  }
  rc = avformat_write_header(m.fmt, &opts);
  av_dict_free(&opts);
  if (rc < 0) {
    *error = std::format("cabeçalho: {}", averror(rc));
    return false;
  }
  m.headerWritten = true;
  return true;
}

PixelInput MediaWriter::pixelInput() const {
  return impl_ != nullptr && impl_->sws != nullptr ? PixelInput::Bgra : PixelInput::Nv12;
}

bool MediaWriter::writeVideo(const std::uint8_t* const planes[2], const int strides[2],
                             std::string* error) {
  Impl& m = *impl_;
  // O mesmo buffer quadro após quadro (o codificador copia o quadro ou guarda
  // uma referência; aí av_frame_make_writable faz um novo): alocar 3 MB a cada
  // quadro custava mais que a cópia.
  int rc = 0;
  if (m.frame->data[0] == nullptr) {
    m.frame->format = m.video->pix_fmt;
    m.frame->width = m.video->width;
    m.frame->height = m.video->height;
    m.frame->color_primaries = AVCOL_PRI_BT709;
    m.frame->color_trc = AVCOL_TRC_BT709;
    m.frame->colorspace = AVCOL_SPC_BT709;
    m.frame->color_range = AVCOL_RANGE_MPEG;
    rc = av_frame_get_buffer(m.frame, 0);
  } else {
    rc = av_frame_make_writable(m.frame);
  }
  if (rc < 0) {
    *error = averror(rc);
    return false;
  }
  if (m.sws == nullptr) {
    const int w = m.video->width;
    const int h = m.video->height;
    for (int y = 0; y < h; ++y) {
      std::memcpy(m.frame->data[0] + static_cast<std::ptrdiff_t>(y) * m.frame->linesize[0],
                  planes[0] + static_cast<std::ptrdiff_t>(y) * strides[0],
                  static_cast<std::size_t>(w));
    }
    for (int y = 0; y < h / 2; ++y) {
      std::memcpy(m.frame->data[1] + static_cast<std::ptrdiff_t>(y) * m.frame->linesize[1],
                  planes[1] + static_cast<std::ptrdiff_t>(y) * strides[1],
                  static_cast<std::size_t>(w));
    }
  } else {
    const std::uint8_t* src[4] = {planes[0], nullptr, nullptr, nullptr};
    const int srcStride[4] = {strides[0], 0, 0, 0};
    sws_scale(m.sws, src, srcStride, 0, m.video->height, m.frame->data, m.frame->linesize);
  }
  m.frame->pts = m.videoPts++;
  rc = avcodec_send_frame(m.video, m.frame);
  if (rc < 0) {
    *error = std::format("codificação do vídeo: {}", averror(rc));
    return false;
  }
  return m.drain(m.video, m.videoStream, error);
}

bool MediaWriter::writeAudio(const float* const channels[2], int frames, std::string* error) {
  Impl& m = *impl_;
  m.pending[0].insert(m.pending[0].end(), channels[0], channels[0] + frames);
  m.pending[1].insert(m.pending[1].end(), channels[1], channels[1] + frames);
  while (static_cast<int>(m.pending[0].size()) >= m.audioFrameSize) {
    if (!m.sendAudio(m.audioFrameSize, error)) {
      return false;
    }
  }
  return true;
}

bool MediaWriter::finish(std::string* error) {
  Impl& m = *impl_;
  if (m.audio != nullptr) {
    if (!m.pending[0].empty() && !m.sendAudio(static_cast<int>(m.pending[0].size()), error)) {
      return false;
    }
    avcodec_send_frame(m.audio, nullptr);
    if (!m.drain(m.audio, m.audioStream, error)) {
      return false;
    }
  }
  if (m.video != nullptr) {
    avcodec_send_frame(m.video, nullptr);
    if (!m.drain(m.video, m.videoStream, error)) {
      return false;
    }
  }
  const int rc = av_write_trailer(m.fmt);
  if (rc < 0) {
    *error = std::format("índice do arquivo: {}", averror(rc));
    return false;
  }
  if (avio_closep(&m.fmt->pb) < 0) {
    *error = "não foi possível fechar o arquivo";
    return false;
  }
  return true;
}

int supportedSampleRate(const char* encoder, int rate) {
  if (std::strcmp(encoder, "libmp3lame") == 0) {
    if (rate == 32000 || rate == 44100 || rate == 48000) {
      return rate;
    }
    return rate < 44100 ? 32000 : (rate % 44100 == 0 ? 44100 : 48000);
  }
  return rate;
}

}  // namespace naar::render
