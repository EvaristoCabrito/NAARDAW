#include "video/proxy.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/imgutils.h>
#include <libswscale/swscale.h>
}

#include <windows.h>

#include <algorithm>
#include <array>
#include <format>
#include <memory>
#include <utility>

#include "core/log.h"
#include "platform/win/paths.h"

namespace naar::video {

namespace {

std::string averror(int code) {
  std::array<char, AV_ERROR_MAX_STRING_SIZE> buf{};
  av_strerror(code, buf.data(), buf.size());
  return {buf.data()};
}

struct InputCloser {
  void operator()(AVFormatContext* f) const { avformat_close_input(&f); }
};
struct OutputCloser {
  void operator()(AVFormatContext* f) const {
    if (f->pb != nullptr) {
      avio_closep(&f->pb);
    }
    avformat_free_context(f);
  }
};
struct CodecCloser {
  void operator()(AVCodecContext* c) const { avcodec_free_context(&c); }
};
struct FrameCloser {
  void operator()(AVFrame* f) const { av_frame_free(&f); }
};
struct PacketCloser {
  void operator()(AVPacket* p) const { av_packet_free(&p); }
};
struct SwsCloser {
  void operator()(SwsContext* s) const { sws_freeContext(s); }
};
using Input = std::unique_ptr<AVFormatContext, InputCloser>;
using Output = std::unique_ptr<AVFormatContext, OutputCloser>;
using Codec = std::unique_ptr<AVCodecContext, CodecCloser>;
using Frame = std::unique_ptr<AVFrame, FrameCloser>;
using Packet = std::unique_ptr<AVPacket, PacketCloser>;
using Sws = std::unique_ptr<SwsContext, SwsCloser>;

Input open(const std::filesystem::path& file, std::string* error) {
  AVFormatContext* f = nullptr;
  const std::string path = platform::toUtf8(file.wstring());
  int rc = avformat_open_input(&f, path.c_str(), nullptr, nullptr);
  if (rc < 0) {
    *error = std::format("não abriu: {}", averror(rc));
    return nullptr;
  }
  Input in(f);
  rc = avformat_find_stream_info(f, nullptr);
  if (rc < 0) {
    *error = std::format("sem informação dos fluxos: {}", averror(rc));
    return nullptr;
  }
  return in;
}

int even(int v) {
  return std::max(2, v / 2 * 2);
}

}  // namespace

bool probeProxy(const std::filesystem::path& file, int stream, ProxyProbe* out,
                std::string* error) {
  Input in = open(file, error);
  if (in == nullptr) {
    return false;
  }
  if (stream < 0 || stream >= static_cast<int>(in->nb_streams) ||
      in->streams[stream]->codecpar->codec_type != AVMEDIA_TYPE_VIDEO) {
    *error = "fluxo de vídeo inexistente";
    return false;
  }
  const AVCodecParameters* par = in->streams[stream]->codecpar;
  out->width = par->width;
  out->height = par->height;
  out->codec = avcodec_get_name(par->codec_id);
  // GOP longo: algum dos primeiros pacotes do fluxo não é quadro-chave.
  out->longGop = false;
  Packet pkt(av_packet_alloc());
  for (int seen = 0; seen < 32 && av_read_frame(in.get(), pkt.get()) >= 0;) {
    if (pkt->stream_index == stream) {
      ++seen;
      if ((pkt->flags & AV_PKT_FLAG_KEY) == 0) {
        out->longGop = true;
      }
    }
    av_packet_unref(pkt.get());
    if (out->longGop) {
      break;
    }
  }
  return true;
}

bool wantsProxy(const ProxyProbe& p) {
  const bool large = static_cast<long long>(p.width) * p.height > 1920LL * 1080LL;
  const bool heavy = (p.codec == "hevc" || p.codec == "av1") && p.longGop;
  return large || heavy;
}

bool makeProxy(const ProxyJob& job, const std::atomic<bool>& cancel, std::atomic<double>* progress,
               std::string* error) {
  Input in = open(job.source, error);
  if (in == nullptr) {
    return false;
  }
  if (job.stream < 0 || job.stream >= static_cast<int>(in->nb_streams) ||
      in->streams[job.stream]->codecpar->codec_type != AVMEDIA_TYPE_VIDEO) {
    *error = "fluxo de vídeo inexistente";
    return false;
  }
  AVStream* vin = in->streams[job.stream];

  // Decodificador por software com metade dos núcleos: a interface fica com
  // o resto.
  const AVCodec* decoder = avcodec_find_decoder(vin->codecpar->codec_id);
  if (decoder == nullptr) {
    *error = std::format("sem decodificador de {}", avcodec_get_name(vin->codecpar->codec_id));
    return false;
  }
  Codec dec(avcodec_alloc_context3(decoder));
  avcodec_parameters_to_context(dec.get(), vin->codecpar);
  dec->pkt_timebase = vin->time_base;
  dec->thread_count = static_cast<int>(std::max(1u, std::thread::hardware_concurrency() / 2));
  dec->thread_type = FF_THREAD_FRAME | FF_THREAD_SLICE;
  int rc = avcodec_open2(dec.get(), decoder, nullptr);
  if (rc < 0) {
    *error = std::format("decodificador: {}", averror(rc));
    return false;
  }

  // MOV com a base de tempo do fluxo original (o quadro n do proxy é o
  // quadro n do original). FLAC e Opus só vão no modo MP4 da mesma família
  // (experimental no FFmpeg); PCM, só no MOV. O demuxer lê os dois.
  bool mp4 = false;
  for (unsigned i = 0; i < in->nb_streams; ++i) {
    const AVCodecID id = in->streams[i]->codecpar->codec_id;
    mp4 = mp4 || (in->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO &&
                  (id == AV_CODEC_ID_FLAC || id == AV_CODEC_ID_OPUS));
  }
  std::filesystem::path part = job.output;
  part += L".part";
  std::error_code ec;
  std::filesystem::create_directories(job.output.parent_path(), ec);
  const std::string partName = platform::toUtf8(part.wstring());
  AVFormatContext* o = nullptr;
  rc = avformat_alloc_output_context2(&o, nullptr, mp4 ? "mp4" : "mov", partName.c_str());
  if (rc < 0 || o == nullptr) {
    *error = std::format("contêiner: {}", averror(rc));
    return false;
  }
  Output out(o);
  out->strict_std_compliance = FF_COMPLIANCE_EXPERIMENTAL;  // FLAC e Opus no MP4

  const AVCodec* mjpeg = avcodec_find_encoder(AV_CODEC_ID_MJPEG);
  if (mjpeg == nullptr) {
    *error = "sem codificador MJPEG";
    return false;
  }
  const int w = even(dec->width / 2);
  const int h = even(dec->height / 2);
  Codec enc(avcodec_alloc_context3(mjpeg));
  enc->width = w;
  enc->height = h;
  enc->pix_fmt = AV_PIX_FMT_YUVJ420P;
  enc->time_base = vin->time_base;
  enc->framerate = vin->avg_frame_rate;
  enc->sample_aspect_ratio = dec->sample_aspect_ratio;
  enc->flags |= AV_CODEC_FLAG_QSCALE;
  enc->global_quality = FF_QP2LAMBDA * 4;
  enc->thread_count = 1;
  if ((out->oformat->flags & AVFMT_GLOBALHEADER) != 0) {
    enc->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
  }
  rc = avcodec_open2(enc.get(), mjpeg, nullptr);
  if (rc < 0) {
    *error = std::format("codificador MJPEG: {}", averror(rc));
    return false;
  }
  AVStream* vout = avformat_new_stream(out.get(), nullptr);  // fluxo 0: o vídeo
  avcodec_parameters_from_context(vout->codecpar, enc.get());
  vout->time_base = vin->time_base;
  vout->avg_frame_rate = vin->avg_frame_rate;
  vout->r_frame_rate = vin->r_frame_rate;

  // Áudio copiado, sem recodificar (o que o MOV aceita).
  std::vector<int> audioMap(in->nb_streams, -1);
  for (unsigned i = 0; i < in->nb_streams; ++i) {
    const AVCodecParameters* par = in->streams[i]->codecpar;
    if (par->codec_type != AVMEDIA_TYPE_AUDIO) {
      continue;
    }
    if (avformat_query_codec(out->oformat, par->codec_id, FF_COMPLIANCE_EXPERIMENTAL) != 1) {
      log::info("Proxy: o áudio {} ({}) não cabe no MOV/MP4 e fica de fora", i,
                avcodec_get_name(par->codec_id));
      continue;
    }
    AVStream* a = avformat_new_stream(out.get(), nullptr);
    avcodec_parameters_copy(a->codecpar, par);
    a->codecpar->codec_tag = 0;
    a->time_base = in->streams[i]->time_base;
    audioMap[i] = a->index;
  }

  rc = avio_open(&out->pb, partName.c_str(), AVIO_FLAG_WRITE);
  if (rc < 0) {
    *error = std::format("não gravou {}: {}", partName, averror(rc));
    return false;
  }
  rc = avformat_write_header(out.get(), nullptr);
  if (rc < 0) {
    *error = std::format("cabeçalho: {}", averror(rc));
    return false;
  }

  Sws sws;
  Frame frame(av_frame_alloc());
  Frame scaled(av_frame_alloc());
  scaled->format = AV_PIX_FMT_YUVJ420P;
  scaled->width = w;
  scaled->height = h;
  av_frame_get_buffer(scaled.get(), 0);
  Packet pkt(av_packet_alloc());
  Packet encoded(av_packet_alloc());
  const double duration = in->duration > 0 ? static_cast<double>(in->duration) / AV_TIME_BASE : 0.0;
  const double start = vin->start_time != AV_NOPTS_VALUE
                           ? static_cast<double>(vin->start_time) * av_q2d(vin->time_base)
                           : 0.0;
  bool failed = false;

  const auto writeEncoded = [&]() {
    while (avcodec_receive_packet(enc.get(), encoded.get()) >= 0) {
      encoded->stream_index = vout->index;
      av_packet_rescale_ts(encoded.get(), enc->time_base, vout->time_base);
      if (av_interleaved_write_frame(out.get(), encoded.get()) < 0) {
        failed = true;
      }
    }
  };
  const auto encodeFrames = [&]() {
    while (avcodec_receive_frame(dec.get(), frame.get()) >= 0) {
      if (sws == nullptr) {
        sws.reset(sws_getContext(frame->width, frame->height,
                                 static_cast<AVPixelFormat>(frame->format), w, h,
                                 AV_PIX_FMT_YUVJ420P, SWS_BILINEAR, nullptr, nullptr, nullptr));
        if (sws == nullptr) {
          *error = "conversão da imagem";
          failed = true;
          return;
        }
      }
      av_frame_make_writable(scaled.get());
      sws_scale(sws.get(), frame->data, frame->linesize, 0, frame->height, scaled->data,
                scaled->linesize);
      const std::int64_t ts = frame->best_effort_timestamp != AV_NOPTS_VALUE
                                  ? frame->best_effort_timestamp
                                  : frame->pts;
      scaled->pts = ts;
      scaled->quality = enc->global_quality;
      scaled->pict_type = AV_PICTURE_TYPE_I;
      if (avcodec_send_frame(enc.get(), scaled.get()) >= 0) {
        writeEncoded();
      }
      if (progress != nullptr && duration > 0.0 && ts != AV_NOPTS_VALUE) {
        progress->store(std::clamp(
            (static_cast<double>(ts) * av_q2d(vin->time_base) - start) / duration, 0.0, 1.0));
      }
      av_frame_unref(frame.get());
    }
  };

  while (!failed && !cancel.load() && av_read_frame(in.get(), pkt.get()) >= 0) {
    if (pkt->stream_index == job.stream) {
      if (avcodec_send_packet(dec.get(), pkt.get()) >= 0) {
        encodeFrames();
      }
    } else if (audioMap[static_cast<std::size_t>(pkt->stream_index)] >= 0) {
      AVStream* a = out->streams[audioMap[static_cast<std::size_t>(pkt->stream_index)]];
      av_packet_rescale_ts(pkt.get(), in->streams[pkt->stream_index]->time_base, a->time_base);
      pkt->stream_index = a->index;
      pkt->pos = -1;
      if (av_interleaved_write_frame(out.get(), pkt.get()) < 0) {
        failed = true;
      }
    }
    av_packet_unref(pkt.get());
  }
  if (!failed && !cancel.load()) {
    avcodec_send_packet(dec.get(), nullptr);
    encodeFrames();
    avcodec_send_frame(enc.get(), nullptr);
    writeEncoded();
    av_write_trailer(out.get());
  }
  out.reset();  // fecha o arquivo antes de renomear
  if (failed || cancel.load()) {
    std::filesystem::remove(part, ec);
    if (failed && error->empty()) {
      *error = "falha ao gravar o proxy";
    }
    return false;
  }
  std::filesystem::rename(part, job.output, ec);
  if (ec) {
    *error = std::format("não renomeou o proxy: {}", ec.message());
    std::filesystem::remove(part, ec);
    return false;
  }
  if (progress != nullptr) {
    progress->store(1.0);
  }
  return true;
}

// --- ProxyMaker -------------------------------------------------------------

ProxyMaker::ProxyMaker(std::function<void()> wake)
    : wake_(std::move(wake)), thread_([this](const std::stop_token& stop) { run(stop); }) {}

ProxyMaker::~ProxyMaker() {
  cancelRunning_ = true;
  thread_.request_stop();
  changed_.notify_all();
}

void ProxyMaker::request(ProxyJob job) {
  {
    const std::lock_guard<std::mutex> lock(mutex_);
    const auto it = status_.find(job.key);
    if (it != status_.end() &&
        (it->second.state == State::Queued || it->second.state == State::Running)) {
      return;
    }
    Status s;
    s.key = job.key;
    s.output = job.output;
    status_[job.key] = s;
    queue_.push_back(std::move(job));
  }
  changed_.notify_all();
}

void ProxyMaker::cancel(std::uint64_t key) {
  const std::lock_guard<std::mutex> lock(mutex_);
  std::erase_if(queue_, [&](const ProxyJob& j) { return j.key == key; });
  if (running_ == key) {
    cancelRunning_ = true;
  }
  status_.erase(key);
}

std::vector<ProxyMaker::Status> ProxyMaker::status() const {
  const std::lock_guard<std::mutex> lock(mutex_);
  std::vector<Status> out;
  for (const auto& [key, s] : status_) {
    out.push_back(s);
    if (key == running_ && s.state == State::Running) {
      out.back().progress = progress_.load();
    }
  }
  return out;
}

bool ProxyMaker::busy() const {
  const std::lock_guard<std::mutex> lock(mutex_);
  return running_ != 0 || !queue_.empty();
}

void ProxyMaker::run(const std::stop_token& stop) {
  log::setThreadName("proxy");
  // Prioridade de fundo (CPU e disco): a interface e o áudio passam na frente.
  SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN);
  for (;;) {
    ProxyJob job;
    {
      std::unique_lock<std::mutex> lock(mutex_);
      changed_.wait(lock, stop, [&] { return !queue_.empty(); });
      if (stop.stop_requested()) {
        return;
      }
      job = std::move(queue_.front());
      queue_.pop_front();
      running_ = job.key;
      cancelRunning_ = false;
      progress_ = 0.0;
      status_[job.key].state = State::Running;
    }
    if (wake_) {
      wake_();
    }
    std::string error;
    const auto t0 = std::chrono::steady_clock::now();
    const bool ok = makeProxy(job, cancelRunning_, &progress_, &error);
    const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    {
      const std::lock_guard<std::mutex> lock(mutex_);
      running_ = 0;
      if (const auto it = status_.find(job.key); it != status_.end()) {
        it->second.state = ok ? State::Done : State::Failed;
        it->second.progress = ok ? 1.0 : progress_.load();
        it->second.error = error;
      }
    }
    if (ok) {
      log::info("Proxy pronto em {:.1f} s: {}", s, platform::toUtf8(job.output.wstring()));
    } else if (!error.empty()) {
      log::warn("Proxy de {} falhou: {}", platform::toUtf8(job.source.wstring()), error);
    }
    if (wake_) {
      wake_();
    }
  }
}

}  // namespace naar::video
