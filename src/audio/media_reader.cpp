#include "audio/media_reader.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>
}

#include <algorithm>
#include <array>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <vector>

#include "platform/win/files.h"

namespace naar::audio {

namespace {

std::string averror(int code) {
  std::array<char, AV_ERROR_MAX_STRING_SIZE> buf{};
  av_strerror(code, buf.data(), buf.size());
  return std::string(buf.data());
}

void quietFfmpeg() {
  static const bool once = [] {
    av_log_set_level(AV_LOG_QUIET);
    return true;
  }();
  (void)once;
}

std::filesystem::path pathFromUtf8(const std::string& s) {
  return std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size()));
}

// Duração de um fluxo em amostras na própria taxa (0 se desconhecida).
std::int64_t streamSamples(const AVFormatContext* fmt, const AVStream* st, int rate) {
  if (rate <= 0) {
    return 0;
  }
  if (st->duration != AV_NOPTS_VALUE && st->duration > 0) {
    return av_rescale_q(st->duration, st->time_base, AVRational{1, rate});
  }
  if (fmt->duration != AV_NOPTS_VALUE && fmt->duration > 0) {
    return av_rescale_q(fmt->duration, AVRational{1, AV_TIME_BASE}, AVRational{1, rate});
  }
  return 0;
}

struct FormatGuard {
  AVFormatContext* fmt = nullptr;
  ~FormatGuard() {
    if (fmt != nullptr) {
      avformat_close_input(&fmt);
    }
  }
};

}  // namespace

std::uint64_t quickHash(const std::string& path, std::uint64_t size, std::uint64_t time) {
  std::uint64_t h = 1469598103934665603ull;
  const auto mix = [&h](const std::uint8_t* p, std::size_t n) {
    for (std::size_t i = 0; i < n; ++i) {
      h ^= p[i];
      h *= 1099511628211ull;
    }
  };
  std::uint8_t header[16];
  for (int i = 0; i < 8; ++i) {
    header[i] = static_cast<std::uint8_t>(size >> (8 * i));
    header[8 + i] = static_cast<std::uint8_t>(time >> (8 * i));
  }
  mix(header, sizeof(header));
  std::ifstream in(pathFromUtf8(path), std::ios::binary);
  std::vector<char> buf(std::size_t{64} * 1024);
  in.read(buf.data(), static_cast<std::streamsize>(buf.size()));
  mix(reinterpret_cast<const std::uint8_t*>(buf.data()), static_cast<std::size_t>(in.gcount()));
  return h;
}

bool probeMedia(const std::string& path, model::Media* out, std::string* error) {
  quietFfmpeg();
  FormatGuard g;
  int rc = avformat_open_input(&g.fmt, path.c_str(), nullptr, nullptr);
  if (rc < 0) {
    *error = std::format("não foi possível abrir: {}", averror(rc));
    return false;
  }
  rc = avformat_find_stream_info(g.fmt, nullptr);
  if (rc < 0) {
    *error = std::format("não foi possível ler os fluxos: {}", averror(rc));
    return false;
  }
  model::Media m;
  m.path = path;
  bool anyAudio = false;
  bool anyVideo = false;
  for (unsigned i = 0; i < g.fmt->nb_streams; ++i) {
    const AVStream* st = g.fmt->streams[i];
    const AVCodecParameters* par = st->codecpar;
    if (par->codec_type == AVMEDIA_TYPE_AUDIO) {
      if (avcodec_find_decoder(par->codec_id) == nullptr || par->sample_rate <= 0 ||
          par->ch_layout.nb_channels <= 0) {
        continue;  // codec fora da lista fechada do NAAR
      }
      model::MediaStream s;
      s.kind = model::MediaStream::Kind::Audio;
      s.index = static_cast<int>(i);
      s.sampleRate = par->sample_rate;
      s.channels = par->ch_layout.nb_channels;
      s.duration = samplesToFlicks(streamSamples(g.fmt, st, par->sample_rate), par->sample_rate);
      m.duration = std::max(m.duration, s.duration);
      m.streams.push_back(s);
      anyAudio = true;
    } else if (par->codec_type == AVMEDIA_TYPE_VIDEO) {
      // Capas (MP3, M4A) não são vídeo; codecs fora da lista fechada, também
      // não (etapa 6).
      if ((st->disposition & AV_DISPOSITION_ATTACHED_PIC) != 0 ||
          avcodec_find_decoder(par->codec_id) == nullptr || par->width <= 0 || par->height <= 0) {
        continue;
      }
      AVRational rate = st->avg_frame_rate;
      if (rate.num <= 0 || rate.den <= 0) {
        rate = st->r_frame_rate;
      }
      if (rate.num <= 0 || rate.den <= 0) {
        continue;  // sem taxa de quadros não há grade para o vídeo
      }
      model::MediaStream s;
      s.kind = model::MediaStream::Kind::Video;
      s.index = static_cast<int>(i);
      s.width = par->width;
      s.height = par->height;
      s.frameRate = {rate.num, rate.den};
      if (st->duration != AV_NOPTS_VALUE && st->duration > 0) {
        s.duration = mulDiv(st->duration, st->time_base.num * kFlicksPerSecond, st->time_base.den,
                            Rounding::Nearest);
      } else if (g.fmt->duration != AV_NOPTS_VALUE && g.fmt->duration > 0) {
        s.duration = mulDiv(g.fmt->duration, kFlicksPerSecond, AV_TIME_BASE, Rounding::Nearest);
      }
      m.duration = std::max(m.duration, s.duration);
      m.streams.push_back(s);
      anyVideo = true;
    }
  }
  if (!anyAudio && !anyVideo) {
    *error = "o arquivo não tem fluxo de áudio nem de vídeo que o NAAR leia";
    return false;
  }
  const platform::FileStamp stamp = platform::fileStamp(pathFromUtf8(path));
  m.fileSize = stamp.size;
  m.fileTime = stamp.writeTime;
  m.quickHash = quickHash(path, stamp.size, stamp.writeTime);
  *out = std::move(m);
  return true;
}

// --- AudioDecoder ---------------------------------------------------------------

struct AudioDecoder::Impl {
  AVFormatContext* fmt = nullptr;
  AVCodecContext* codec = nullptr;
  SwrContext* swr = nullptr;
  AVPacket* packet = nullptr;
  AVFrame* frame = nullptr;
  int stream = -1;
  AVRational timeBase{1, 1};
  std::int64_t startPts = 0;
  int srcRate = 0;
  int srcChannels = 0;
  int outRate = 0;
  bool mono = false;
  std::int64_t length = 0;

  // Saída convertida ainda não entregue.
  std::vector<float> bufL;
  std::vector<float> bufR;
  std::size_t bufPos = 0;
  std::size_t bufLen = 0;

  std::int64_t position = 0;    // próximo quadro entregue (taxa de saída)
  std::int64_t dropSource = 0;  // amostras da fonte a descartar até o alvo
  bool needPts = false;         // depois de seek: o primeiro quadro decide o descarte
  std::int64_t seekTarget = 0;  // alvo na taxa da fonte
  bool decoderDone = false;
  bool done = false;

  ~Impl() { close(); }

  void close() {
    swr_free(&swr);
    avcodec_free_context(&codec);
    if (fmt != nullptr) {
      avformat_close_input(&fmt);
    }
    av_packet_free(&packet);
    av_frame_free(&frame);
    stream = -1;
  }

  bool initSwr(const AVFrame* f) {
    swr_free(&swr);
    AVChannelLayout in{};
    if (f->ch_layout.order == AV_CHANNEL_ORDER_UNSPEC || f->ch_layout.nb_channels <= 0) {
      av_channel_layout_default(&in, std::max(f->ch_layout.nb_channels, 1));
    } else {
      av_channel_layout_copy(&in, &f->ch_layout);
    }
    mono = in.nb_channels == 1;
    AVChannelLayout outLayout{};
    av_channel_layout_default(&outLayout, mono ? 1 : 2);
    const int rc =
        swr_alloc_set_opts2(&swr, &outLayout, AV_SAMPLE_FMT_FLTP, outRate, &in,
                            static_cast<AVSampleFormat>(f->format), f->sample_rate, 0, nullptr);
    av_channel_layout_uninit(&in);
    av_channel_layout_uninit(&outLayout);
    return rc >= 0 && swr_init(swr) >= 0;
  }

  void ensureCapacity(std::size_t frames) {
    if (bufL.size() < bufLen + frames) {
      // Compacta antes de crescer.
      if (bufPos > 0) {
        std::copy(bufL.begin() + static_cast<std::ptrdiff_t>(bufPos),
                  bufL.begin() + static_cast<std::ptrdiff_t>(bufLen), bufL.begin());
        std::copy(bufR.begin() + static_cast<std::ptrdiff_t>(bufPos),
                  bufR.begin() + static_cast<std::ptrdiff_t>(bufLen), bufR.begin());
        bufLen -= bufPos;
        bufPos = 0;
      }
      if (bufL.size() < bufLen + frames) {
        bufL.resize(bufLen + frames);
        bufR.resize(bufLen + frames);
      }
    }
  }

  // Converte `count` amostras do quadro a partir de `skip`. data == nullptr:
  // esvazia o conversor no fim.
  void convert(const AVFrame* f, int skip, int count) {
    if (swr == nullptr) {
      return;
    }
    const int maxOut = swr_get_out_samples(swr, count) + 16;
    ensureCapacity(static_cast<std::size_t>(maxOut));
    std::uint8_t* outPlanes[2] = {reinterpret_cast<std::uint8_t*>(bufL.data() + bufLen),
                                  reinterpret_cast<std::uint8_t*>(bufR.data() + bufLen)};
    const std::uint8_t* inPlanes[AV_NUM_DATA_POINTERS] = {};
    const std::uint8_t** in = nullptr;
    if (f != nullptr) {
      const auto fmtIn = static_cast<AVSampleFormat>(f->format);
      const int bytes = av_get_bytes_per_sample(fmtIn);
      const int channels = f->ch_layout.nb_channels;
      if (av_sample_fmt_is_planar(fmtIn) != 0) {
        for (int c = 0; c < channels && c < AV_NUM_DATA_POINTERS; ++c) {
          inPlanes[c] = f->extended_data[c] + static_cast<std::ptrdiff_t>(skip) * bytes;
        }
      } else {
        inPlanes[0] = f->extended_data[0] + static_cast<std::ptrdiff_t>(skip) * bytes * channels;
      }
      in = inPlanes;
    }
    const int got = swr_convert(swr, outPlanes, maxOut, in, f != nullptr ? count : 0);
    if (got <= 0) {
      return;
    }
    if (mono) {
      std::copy_n(bufL.data() + bufLen, got, bufR.data() + bufLen);
    }
    bufLen += static_cast<std::size_t>(got);
  }

  void takeFrame(const AVFrame* f) {
    if (swr == nullptr && !initSwr(f)) {
      done = true;
      return;
    }
    int skip = 0;
    if (needPts) {
      needPts = false;
      std::int64_t pts = f->best_effort_timestamp;
      if (pts == AV_NOPTS_VALUE) {
        pts = f->pts;
      }
      if (pts != AV_NOPTS_VALUE) {
        const std::int64_t at = av_rescale_q(pts - startPts, timeBase, AVRational{1, srcRate});
        dropSource = std::max<std::int64_t>(0, seekTarget - at);
      }
    }
    if (dropSource > 0) {
      const std::int64_t d = std::min<std::int64_t>(dropSource, f->nb_samples);
      dropSource -= d;
      skip = static_cast<int>(d);
    }
    if (skip < f->nb_samples) {
      convert(f, skip, f->nb_samples - skip);
    }
  }

  // Decodifica até haver mais saída ou o arquivo acabar.
  void decodeMore() {
    while (!done) {
      int rc = avcodec_receive_frame(codec, frame);
      if (rc == 0) {
        takeFrame(frame);
        av_frame_unref(frame);
        return;
      }
      if (rc == AVERROR_EOF) {
        convert(nullptr, 0, 0);  // resto do conversor
        done = true;
        return;
      }
      if (rc != AVERROR(EAGAIN)) {
        done = true;
        return;
      }
      if (decoderDone) {
        done = true;
        return;
      }
      rc = av_read_frame(fmt, packet);
      if (rc < 0) {
        avcodec_send_packet(codec, nullptr);
        decoderDone = true;
        continue;
      }
      if (packet->stream_index == stream) {
        avcodec_send_packet(codec, packet);
      }
      av_packet_unref(packet);
    }
  }
};

AudioDecoder::AudioDecoder() : impl_(std::make_unique<Impl>()) {}
AudioDecoder::~AudioDecoder() = default;

bool AudioDecoder::open(const std::string& path, int audioStream, int outputRate,
                        std::string* error) {
  quietFfmpeg();
  close();
  Impl& d = *impl_;
  int rc = avformat_open_input(&d.fmt, path.c_str(), nullptr, nullptr);
  if (rc < 0) {
    *error = std::format("não foi possível abrir: {}", averror(rc));
    return false;
  }
  rc = avformat_find_stream_info(d.fmt, nullptr);
  if (rc < 0) {
    *error = std::format("não foi possível ler os fluxos: {}", averror(rc));
    d.close();
    return false;
  }
  int seen = 0;
  for (unsigned i = 0; i < d.fmt->nb_streams; ++i) {
    const AVCodecParameters* par = d.fmt->streams[i]->codecpar;
    if (par->codec_type == AVMEDIA_TYPE_AUDIO && avcodec_find_decoder(par->codec_id) != nullptr &&
        par->sample_rate > 0 && par->ch_layout.nb_channels > 0) {
      if (seen == audioStream) {
        d.stream = static_cast<int>(i);
        break;
      }
      ++seen;
    }
  }
  if (d.stream < 0) {
    *error = "fluxo de áudio não encontrado";
    d.close();
    return false;
  }
  AVStream* st = d.fmt->streams[d.stream];
  for (unsigned i = 0; i < d.fmt->nb_streams; ++i) {
    if (static_cast<int>(i) != d.stream) {
      d.fmt->streams[i]->discard = AVDISCARD_ALL;
    }
  }
  const AVCodec* dec = avcodec_find_decoder(st->codecpar->codec_id);
  d.codec = avcodec_alloc_context3(dec);
  if (d.codec == nullptr || avcodec_parameters_to_context(d.codec, st->codecpar) < 0 ||
      avcodec_open2(d.codec, dec, nullptr) < 0) {
    *error = "não foi possível abrir o decodificador";
    d.close();
    return false;
  }
  d.packet = av_packet_alloc();
  d.frame = av_frame_alloc();
  d.timeBase = st->time_base;
  d.startPts = st->start_time != AV_NOPTS_VALUE ? st->start_time : 0;
  d.srcRate = st->codecpar->sample_rate;
  d.srcChannels = st->codecpar->ch_layout.nb_channels;
  d.outRate = outputRate > 0 ? outputRate : d.srcRate;
  d.length = av_rescale(streamSamples(d.fmt, st, d.srcRate), d.outRate, d.srcRate);
  d.bufPos = d.bufLen = 0;
  d.position = 0;
  d.dropSource = 0;
  d.needPts = false;
  d.decoderDone = d.done = false;
  return true;
}

void AudioDecoder::close() {
  impl_->close();
}

bool AudioDecoder::isOpen() const noexcept {
  return impl_->stream >= 0;
}

int AudioDecoder::sourceRate() const noexcept {
  return impl_->srcRate;
}

int AudioDecoder::sourceChannels() const noexcept {
  return impl_->srcChannels;
}

std::int64_t AudioDecoder::lengthFrames() const noexcept {
  return impl_->length;
}

std::int64_t AudioDecoder::position() const noexcept {
  return impl_->position;
}

bool AudioDecoder::seek(std::int64_t frame) {
  Impl& d = *impl_;
  if (d.stream < 0) {
    return false;
  }
  frame = std::max<std::int64_t>(0, frame);
  if (frame == d.position && !d.done) {
    return true;
  }
  const std::int64_t target = av_rescale(frame, d.srcRate, d.outRate);
  const std::int64_t ts = av_rescale_q(target, AVRational{1, d.srcRate}, d.timeBase) + d.startPts;
  if (av_seek_frame(d.fmt, d.stream, ts, AVSEEK_FLAG_BACKWARD) < 0 &&
      av_seek_frame(d.fmt, d.stream, d.startPts, AVSEEK_FLAG_BACKWARD) < 0) {
    return false;
  }
  avcodec_flush_buffers(d.codec);
  swr_free(&d.swr);  // estado do filtro recomeça
  d.bufPos = d.bufLen = 0;
  d.seekTarget = target;
  d.dropSource = target;  // sem pts: conta a partir do começo
  d.needPts = true;
  d.decoderDone = d.done = false;
  d.position = frame;
  return true;
}

int AudioDecoder::read(float* left, float* right, int frames) {
  Impl& d = *impl_;
  int written = 0;
  while (written < frames && d.stream >= 0) {
    if (d.bufPos == d.bufLen) {
      if (d.done) {
        break;
      }
      d.decodeMore();
      continue;
    }
    const auto n = static_cast<int>(
        std::min<std::size_t>(d.bufLen - d.bufPos, static_cast<std::size_t>(frames - written)));
    std::copy_n(d.bufL.data() + d.bufPos, n, left + written);
    std::copy_n(d.bufR.data() + d.bufPos, n, right + written);
    d.bufPos += static_cast<std::size_t>(n);
    written += n;
  }
  d.position += written;
  return written;
}

}  // namespace naar::audio
