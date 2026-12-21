#include "video_media.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/opt.h>
}

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <format>
#include <numbers>
#include <vector>

#include "platform/win/paths.h"

namespace naar::testmedia {
namespace {

constexpr int kAudioRate = 48000;
constexpr std::uint8_t kBlack = 16;
constexpr std::uint8_t kWhite = 235;

std::string averror(int code) {
  std::array<char, AV_ERROR_MAX_STRING_SIZE> buf{};
  av_strerror(code, buf.data(), buf.size());
  return std::string(buf.data());
}

std::int64_t frameCount(const VideoSpec& s) {
  return std::llround(s.seconds * s.fpsNum / s.fpsDen);
}

bool isFlash(const VideoSpec& s, std::int64_t n) {
  if (!s.flash) {
    return false;
  }
  const auto k = static_cast<int>((n * s.fpsDen * 2 + s.fpsNum) / (2 * std::int64_t{s.fpsNum}));
  return k >= 1 && flashFrame(s, k) == n;
}

struct Muxer {
  AVFormatContext* fmt = nullptr;
  AVCodecContext* video = nullptr;  // MJPEG e ProRes; o H.264 vem do escritor
  AVCodecContext* audio = nullptr;
  AVStream* videoStream = nullptr;
  AVStream* audioStream = nullptr;
  AVPacket* packet = nullptr;
  AVFrame* frame = nullptr;
  bool headerWritten = false;

  ~Muxer() {
    avcodec_free_context(&video);
    avcodec_free_context(&audio);
    av_packet_free(&packet);
    av_frame_free(&frame);
    if (fmt != nullptr) {
      if ((fmt->oformat->flags & AVFMT_NOFILE) == 0) {
        avio_closep(&fmt->pb);
      }
      avformat_free_context(fmt);
    }
  }
};

// Entrega os pacotes prontos de um codificador ao arquivo.
bool drain(Muxer& m, AVCodecContext* ctx, AVStream* st, std::string* error) {
  for (;;) {
    const int rc = avcodec_receive_packet(ctx, m.packet);
    if (rc == AVERROR(EAGAIN) || rc == AVERROR_EOF) {
      return true;
    }
    if (rc < 0) {
      *error = std::format("codificação: {}", averror(rc));
      return false;
    }
    av_packet_rescale_ts(m.packet, ctx->time_base, st->time_base);
    m.packet->stream_index = st->index;
    const int wr = av_interleaved_write_frame(m.fmt, m.packet);
    if (wr < 0) {
      *error = std::format("gravação: {}", averror(wr));
      return false;
    }
  }
}

bool openEncoder(Muxer& m, AVCodecContext* ctx, AVStream* st, std::string* error) {
  if ((m.fmt->oformat->flags & AVFMT_GLOBALHEADER) != 0) {
    ctx->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
  }
  int rc = avcodec_open2(ctx, ctx->codec, nullptr);
  if (rc < 0) {
    *error = std::format("{}: {}", ctx->codec->name, averror(rc));
    return false;
  }
  rc = avcodec_parameters_from_context(st->codecpar, ctx);
  if (rc < 0) {
    *error = averror(rc);
    return false;
  }
  st->time_base = ctx->time_base;
  return true;
}

void setColor(AVCodecParameters* par) {
  par->color_primaries = AVCOL_PRI_BT709;
  par->color_trc = AVCOL_TRC_BT709;
  par->color_space = AVCOL_SPC_BT709;
}

// Quadro de MJPEG (8 bits, faixa cheia) ou ProRes (10 bits, faixa limitada):
// o mesmo desenho do escritor H.264 no modo plano.
void fillFrame(AVFrame* f, const VideoSpec& s, std::uint8_t background, std::uint32_t code) {
  const bool tenBit = s.codec == VideoCodec::ProRes;
  const bool full = s.codec == VideoCodec::Mjpeg;
  const bool nv12 = s.codec == VideoCodec::Hevc;
  const auto map = [&](int v) {
    if (full) {
      v = ((v - 16) * 255 + 109) / 219;
    }
    return tenBit ? v * 4 : v;
  };
  const int codeTop = 16 * ((s.height + 15) / 16 - 1);
  const int bg = map(background);
  const int one = map(kCodeOne);
  const int zero = map(kCodeZero);
  for (int y = 0; y < s.height; ++y) {
    for (int x = 0; x < s.width; ++x) {
      int v = bg;
      if (y >= codeTop && x / 16 < kCodeBits) {
        v = ((code >> (x / 16)) & 1u) != 0 ? one : zero;
      }
      if (tenBit) {
        auto* row =
            reinterpret_cast<std::uint16_t*>(f->data[0] + std::ptrdiff_t{y} * f->linesize[0]);
        row[x] = static_cast<std::uint16_t>(v);
      } else {
        f->data[0][std::ptrdiff_t{y} * f->linesize[0] + x] = static_cast<std::uint8_t>(v);
      }
    }
  }
  const int chromaH = tenBit ? s.height : (s.height + 1) / 2;
  const int chromaW = (s.width + 1) / 2;
  if (nv12) {  // U e V intercalados num plano só
    for (int y = 0; y < chromaH; ++y) {
      std::fill_n(f->data[1] + std::ptrdiff_t{y} * f->linesize[1], chromaW * 2, std::uint8_t{128});
    }
    return;
  }
  for (int p = 1; p <= 2; ++p) {
    for (int y = 0; y < chromaH; ++y) {
      std::uint8_t* row = f->data[p] + std::ptrdiff_t{y} * f->linesize[p];
      if (tenBit) {
        std::fill_n(reinterpret_cast<std::uint16_t*>(row), chromaW, std::uint16_t{512});
      } else {
        std::fill_n(row, chromaW, std::uint8_t{128});
      }
    }
  }
}

}  // namespace

std::int64_t flashFrame(const VideoSpec& s, int second) {
  return (std::int64_t{second} * s.fpsNum * 2 + s.fpsDen) / (2 * std::int64_t{s.fpsDen});
}

std::int64_t beepSample(const VideoSpec& s, int second) {
  const std::int64_t f = flashFrame(s, second);
  return (f * kAudioRate * s.fpsDen * 2 + s.fpsNum) / (2 * std::int64_t{s.fpsNum});
}

bool writeVideo(const std::filesystem::path& path, const VideoSpec& s, std::string* error) {
  av_log_set_level(AV_LOG_ERROR);
  const std::string name = platform::toUtf8(path.wstring());
  Muxer m;
  int rc = avformat_alloc_output_context2(&m.fmt, nullptr, nullptr, name.c_str());
  if (rc < 0 || m.fmt == nullptr) {
    *error = std::format("formato de {}: {}", name, averror(rc));
    return false;
  }
  m.fmt->strict_std_compliance = FF_COMPLIANCE_EXPERIMENTAL;  // FLAC em MP4
  m.packet = av_packet_alloc();
  m.frame = av_frame_alloc();
  const AVRational frameTb{s.fpsDen, s.fpsNum};
  const int gop = s.gop > 0 ? s.gop : static_cast<int>(std::lround(2.0 * s.fpsNum / s.fpsDen));

  // Vídeo.
  m.videoStream = avformat_new_stream(m.fmt, nullptr);
  m.videoStream->avg_frame_rate = AVRational{s.fpsNum, s.fpsDen};
  H264Config hc;
  hc.width = s.width;
  hc.height = s.height;
  hc.fpsNum = s.fpsNum;
  hc.fpsDen = s.fpsDen;
  hc.gop = gop;
  hc.texture = s.texture;
  H264Writer writer(hc);
  if (s.codec == VideoCodec::H264) {
    AVCodecParameters* par = m.videoStream->codecpar;
    par->codec_type = AVMEDIA_TYPE_VIDEO;
    par->codec_id = AV_CODEC_ID_H264;
    par->width = s.width;
    par->height = s.height;
    par->format = AV_PIX_FMT_YUV420P;
    par->profile = AV_PROFILE_H264_CONSTRAINED_BASELINE;
    par->color_range = AVCOL_RANGE_MPEG;
    setColor(par);
    const std::vector<std::uint8_t> headers = writer.headers();
    par->extradata =
        static_cast<std::uint8_t*>(av_mallocz(headers.size() + AV_INPUT_BUFFER_PADDING_SIZE));
    std::memcpy(par->extradata, headers.data(), headers.size());
    par->extradata_size = static_cast<int>(headers.size());
    m.videoStream->time_base = frameTb;
  } else if (s.codec == VideoCodec::Hevc) {
    // O primeiro codificador de hardware que abrir.
    for (const char* encoder : {"hevc_nvenc", "hevc_amf", "hevc_qsv", "hevc_mf"}) {
      const AVCodec* codec = avcodec_find_encoder_by_name(encoder);
      if (codec == nullptr) {
        continue;
      }
      AVCodecContext* c = avcodec_alloc_context3(codec);
      c->width = s.width;
      c->height = s.height;
      c->time_base = frameTb;
      c->framerate = AVRational{s.fpsNum, s.fpsDen};
      c->pix_fmt = AV_PIX_FMT_NV12;
      c->gop_size = gop;
      c->max_b_frames = 0;
      c->bit_rate = 20'000'000;
      c->color_range = AVCOL_RANGE_MPEG;
      c->color_primaries = AVCOL_PRI_BT709;
      c->color_trc = AVCOL_TRC_BT709;
      c->colorspace = AVCOL_SPC_BT709;
      if ((m.fmt->oformat->flags & AVFMT_GLOBALHEADER) != 0) {
        c->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
      }
      if (avcodec_open2(c, codec, nullptr) >= 0) {
        m.video = c;
        break;
      }
      avcodec_free_context(&c);
    }
    if (m.video == nullptr) {
      *error = kNoHevcEncoder;
      return false;
    }
    if (avcodec_parameters_from_context(m.videoStream->codecpar, m.video) < 0) {
      *error = "parâmetros do HEVC";
      return false;
    }
    m.videoStream->time_base = m.video->time_base;
  } else {
    const bool prores = s.codec == VideoCodec::ProRes;
    const AVCodec* codec = avcodec_find_encoder_by_name(prores ? "prores_ks" : "mjpeg");
    if (codec == nullptr) {
      *error = "codificador de vídeo ausente no FFmpeg do build";
      return false;
    }
    m.video = avcodec_alloc_context3(codec);
    m.video->width = s.width;
    m.video->height = s.height;
    m.video->time_base = frameTb;
    m.video->framerate = AVRational{s.fpsNum, s.fpsDen};
    m.video->pix_fmt = prores ? AV_PIX_FMT_YUV422P10LE : AV_PIX_FMT_YUV420P;
    m.video->color_range = prores ? AVCOL_RANGE_MPEG : AVCOL_RANGE_JPEG;
    m.video->color_primaries = AVCOL_PRI_BT709;
    m.video->color_trc = AVCOL_TRC_BT709;
    m.video->colorspace = AVCOL_SPC_BT709;
    if (!prores) {
      m.video->flags |= AV_CODEC_FLAG_QSCALE;
      m.video->global_quality = FF_QP2LAMBDA * 3;
    }
    if (!openEncoder(m, m.video, m.videoStream, error)) {
      return false;
    }
  }

  // Áudio: FLAC no MP4, PCM no MOV.
  const std::int64_t frames = frameCount(s);
  const std::int64_t audioTotal =
      (frames * kAudioRate * s.fpsDen + s.fpsNum / 2) / std::int64_t{s.fpsNum};
  if (s.audio) {
    const bool mov = path.extension() == ".mov";
    const AVCodec* codec = avcodec_find_encoder(mov ? AV_CODEC_ID_PCM_S16LE : AV_CODEC_ID_FLAC);
    m.audio = avcodec_alloc_context3(codec);
    m.audio->sample_rate = kAudioRate;
    m.audio->sample_fmt = AV_SAMPLE_FMT_S16;
    av_channel_layout_default(&m.audio->ch_layout, 2);
    m.audio->time_base = AVRational{1, kAudioRate};
    m.audioStream = avformat_new_stream(m.fmt, nullptr);
    if (!openEncoder(m, m.audio, m.audioStream, error)) {
      return false;
    }
  }

  if ((m.fmt->oformat->flags & AVFMT_NOFILE) == 0) {
    rc = avio_open(&m.fmt->pb, name.c_str(), AVIO_FLAG_WRITE);
    if (rc < 0) {
      *error = std::format("não abriu {}: {}", name, averror(rc));
      return false;
    }
  }
  rc = avformat_write_header(m.fmt, nullptr);
  if (rc < 0) {
    *error = std::format("cabeçalho: {}", averror(rc));
    return false;
  }

  // Bips: 10 ms de 1 kHz a partir do início de cada quadro de flash.
  std::vector<std::int64_t> beeps;
  for (int k = 1; s.flash && flashFrame(s, k) < frames; ++k) {
    beeps.push_back(beepSample(s, k));
  }
  constexpr int kBeepSamples = kAudioRate / 100;
  const int audioBlock = m.audio != nullptr && m.audio->frame_size > 0 ? m.audio->frame_size : 1024;

  std::int64_t n = 0;
  std::int64_t audioPos = 0;
  while (n < frames || (m.audio != nullptr && audioPos < audioTotal)) {
    const bool videoTurn = n < frames && (m.audio == nullptr || audioPos >= audioTotal ||
                                          n * s.fpsDen * kAudioRate <= audioPos * s.fpsNum);
    if (videoTurn) {
      const std::uint8_t bg = isFlash(s, n) ? kWhite : kBlack;
      const auto code = static_cast<std::uint32_t>(n);
      if (m.video == nullptr) {
        bool key = false;
        const std::vector<std::uint8_t> data = writer.encode(bg, code, &key);
        rc = av_new_packet(m.packet, static_cast<int>(data.size()));
        if (rc < 0) {
          *error = averror(rc);
          return false;
        }
        std::memcpy(m.packet->data, data.data(), data.size());
        m.packet->pts = n;
        m.packet->dts = n;
        m.packet->duration = 1;
        m.packet->flags = key ? AV_PKT_FLAG_KEY : 0;
        m.packet->stream_index = m.videoStream->index;
        av_packet_rescale_ts(m.packet, frameTb, m.videoStream->time_base);
        rc = av_interleaved_write_frame(m.fmt, m.packet);
        if (rc < 0) {
          *error = std::format("gravação: {}", averror(rc));
          return false;
        }
      } else {
        av_frame_unref(m.frame);
        m.frame->format = m.video->pix_fmt;
        m.frame->width = s.width;
        m.frame->height = s.height;
        rc = av_frame_get_buffer(m.frame, 0);
        if (rc < 0) {
          *error = averror(rc);
          return false;
        }
        fillFrame(m.frame, s, bg, code);
        m.frame->pts = n;
        rc = avcodec_send_frame(m.video, m.frame);
        if (rc < 0 || !drain(m, m.video, m.videoStream, error)) {
          if (rc < 0) {
            *error = averror(rc);
          }
          return false;
        }
      }
      ++n;
      continue;
    }
    const int count = static_cast<int>(std::min<std::int64_t>(audioBlock, audioTotal - audioPos));
    av_frame_unref(m.frame);
    m.frame->format = AV_SAMPLE_FMT_S16;
    m.frame->sample_rate = kAudioRate;
    m.frame->nb_samples = count;
    av_channel_layout_default(&m.frame->ch_layout, 2);
    rc = av_frame_get_buffer(m.frame, 0);
    if (rc < 0) {
      *error = averror(rc);
      return false;
    }
    auto* out = reinterpret_cast<std::int16_t*>(m.frame->data[0]);
    for (int i = 0; i < count; ++i) {
      const std::int64_t t = audioPos + i;
      double v = 0.0;
      for (const std::int64_t b : beeps) {
        if (t >= b && t < b + kBeepSamples) {
          v = 0.5 *
              std::sin(2.0 * std::numbers::pi * 1000.0 * static_cast<double>(t - b) / kAudioRate);
        }
      }
      const auto sample = static_cast<std::int16_t>(std::lround(v * 32767.0));
      out[2 * static_cast<std::size_t>(i)] = sample;
      out[2 * static_cast<std::size_t>(i) + 1] = sample;
    }
    m.frame->pts = audioPos;
    rc = avcodec_send_frame(m.audio, m.frame);
    if (rc < 0 || !drain(m, m.audio, m.audioStream, error)) {
      if (rc < 0) {
        *error = averror(rc);
      }
      return false;
    }
    audioPos += count;
  }
  for (AVCodecContext* ctx : {m.video, m.audio}) {
    if (ctx != nullptr) {
      avcodec_send_frame(ctx, nullptr);
      if (!drain(m, ctx, ctx == m.video ? m.videoStream : m.audioStream, error)) {
        return false;
      }
    }
  }
  rc = av_write_trailer(m.fmt);
  if (rc < 0) {
    *error = std::format("final do arquivo: {}", averror(rc));
    return false;
  }
  return true;
}

}  // namespace naar::testmedia
