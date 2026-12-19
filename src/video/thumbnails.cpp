#include "video/thumbnails.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/imgutils.h>
#include <libswscale/swscale.h>
}

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <format>
#include <fstream>
#include <iterator>
#include <system_error>

#include "video/video_decoder.h"

namespace fs = std::filesystem;

namespace naar::video {
namespace {

constexpr std::size_t kMaxThumbs = 1500;  // texturas na memória (~60 KB cada)
constexpr std::size_t kMaxQueue = 256;    // pedidos esperando (os mais novos primeiro)

// Os formatos "J" estão obsoletos no swscale: o mesmo formato sem J (a faixa
// cheia vai à parte).
AVPixelFormat plainFormat(AVPixelFormat f) {
  switch (f) {
    case AV_PIX_FMT_YUVJ420P:
      return AV_PIX_FMT_YUV420P;
    case AV_PIX_FMT_YUVJ422P:
      return AV_PIX_FMT_YUV422P;
    case AV_PIX_FMT_YUVJ444P:
      return AV_PIX_FMT_YUV444P;
    case AV_PIX_FMT_YUVJ440P:
      return AV_PIX_FMT_YUV440P;
    default:
      return f;
  }
}

// Converte entre RGBA e o YUV do JPEG com o swscale. O YUV do JPEG (JFIF) é
// sempre BT.601 de faixa cheia.
bool convert(const std::uint8_t* const src[4], const int srcStride[4], AVPixelFormat srcFormat,
             std::uint8_t* const dst[4], const int dstStride[4], AVPixelFormat dstFormat, int width,
             int height) {
  SwsContext* sws = sws_getContext(width, height, plainFormat(srcFormat), width, height,
                                   plainFormat(dstFormat), SWS_BILINEAR, nullptr, nullptr, nullptr);
  if (sws == nullptr) {
    return false;
  }
  const int* coeffs = sws_getCoefficients(SWS_CS_ITU601);
  sws_setColorspaceDetails(sws, coeffs, 1, coeffs, 1, 0, 1 << 16, 1 << 16);
  const int rows = sws_scale(sws, src, srcStride, 0, height, dst, dstStride);
  sws_freeContext(sws);
  return rows == height;
}

}  // namespace

ThumbnailCache::ThumbnailCache(fs::path cacheDir, std::function<void()> ready)
    : cacheDir_(std::move(cacheDir)), ready_(std::move(ready)) {
  thread_ = std::thread([this] { run(); });
}

ThumbnailCache::~ThumbnailCache() {
  {
    const std::lock_guard lock(mutex_);
    quit_ = true;
  }
  wake_.notify_all();
  thread_.join();
}

void ThumbnailCache::setDevice(ID3D11Device* device) {
  const std::lock_guard lock(mutex_);
  device_ = device;
  // As texturas eram do dispositivo antigo: voltam do disco quando pedidas.
  for (auto it = thumbs_.begin(); it != thumbs_.end();) {
    if (it->second.srv != nullptr) {
      it = thumbs_.erase(it);
    } else {
      ++it;
    }
  }
}

std::string ThumbnailCache::mediaKeyOf(const Source& s) {
  return std::format("{:016x}_{}", s.quickHash, s.stream);
}

ThumbnailCache::Image ThumbnailCache::get(const Source& source, Flicks sourceTime) {
  if (source.frameRate.num <= 0 || source.frameRate.den <= 0) {
    return {};
  }
  const std::string mk = mediaKeyOf(source);
  const std::lock_guard lock(mutex_);
  Media& m = media_[mk];
  if (!m.ready) {
    if (!m.loading) {
      m.loading = true;
      queue_.push_front({mk, {}, source, 0});
      wake_.notify_one();
    }
    return {};
  }
  if (m.keyframes.empty()) {
    return {};
  }
  const std::int64_t frame = flicksToFrames(std::max<Flicks>(sourceTime, 0), source.frameRate);
  auto kf = std::upper_bound(m.keyframes.begin(), m.keyframes.end(), frame);
  if (kf != m.keyframes.begin()) {
    --kf;
  }
  const std::string key = std::format("{}_{}", mk, *kf);
  auto it = thumbs_.find(key);
  if (it == thumbs_.end()) {
    it = thumbs_.emplace(key, Thumb{}).first;
    it->second.pending = true;
    queue_.push_front({mk, key, source, *kf});
    while (queue_.size() > kMaxQueue) {
      // Saiu da tela há muito tempo: esquece (volta a pedir se aparecer).
      const auto old = thumbs_.find(queue_.back().thumbKey);
      if (old != thumbs_.end() && old->second.pending) {
        thumbs_.erase(old);
      }
      queue_.pop_back();
    }
    wake_.notify_one();
    evict();
    return {};
  }
  Thumb& t = it->second;
  t.lastUse = ++useClock_;
  if (t.failed || t.pending) {
    return {};
  }
  if (t.srv == nullptr && !t.rgba.empty() && device_ != nullptr) {
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = static_cast<UINT>(t.width);
    desc.Height = static_cast<UINT>(t.height);
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA data{};
    data.pSysMem = t.rgba.data();
    data.SysMemPitch = static_cast<UINT>(t.width) * 4;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> tex;
    if (FAILED(device_->CreateTexture2D(&desc, &data, &tex)) ||
        FAILED(device_->CreateShaderResourceView(tex.Get(), nullptr, &t.srv))) {
      t.failed = true;
      return {};
    }
    t.rgba.clear();
    t.rgba.shrink_to_fit();
  }
  return t.srv != nullptr ? Image{t.srv.Get(), t.width, t.height} : Image{};
}

void ThumbnailCache::evict() {
  if (thumbs_.size() <= kMaxThumbs) {
    return;
  }
  std::vector<std::pair<std::uint64_t, std::string>> order;
  order.reserve(thumbs_.size());
  for (const auto& [key, t] : thumbs_) {
    if (!t.pending) {
      order.emplace_back(t.lastUse, key);
    }
  }
  std::sort(order.begin(), order.end());
  const std::size_t drop = std::min(order.size(), thumbs_.size() - kMaxThumbs + kMaxThumbs / 5);
  for (std::size_t i = 0; i < drop; ++i) {
    thumbs_.erase(order[i].second);
  }
}

std::uint64_t ThumbnailCache::generated() const {
  const std::lock_guard lock(mutex_);
  return generated_;
}

std::uint64_t ThumbnailCache::loadedFromDisk() const {
  const std::lock_guard lock(mutex_);
  return loaded_;
}

void ThumbnailCache::run() {
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
  VideoDecoder dec;
  std::string openKey;
  std::vector<std::uint8_t> rgba;
  for (;;) {
    Job job;
    {
      std::unique_lock lock(mutex_);
      wake_.wait(lock, [this] { return quit_ || !queue_.empty(); });
      if (quit_) {
        return;
      }
      job = std::move(queue_.front());
      queue_.pop_front();
    }
    const auto openSource = [&]() {
      if (openKey == job.mediaKey && dec.isOpen()) {
        return true;
      }
      openKey.clear();
      VideoDecoder::Options o;
      o.hardware = false;
      o.threads = 2;
      std::string error;
      if (!dec.open(job.source.path, job.source.stream, o, &error)) {
        return false;
      }
      openKey = job.mediaKey;
      return true;
    };

    if (job.thumbKey.empty()) {
      std::vector<std::int64_t> keys;
      if (openSource()) {
        keys = dec.keyframes();
        if (keys.empty()) {
          // Sem índice: uma miniatura a cada 2 s.
          const std::int64_t step =
              std::max<std::int64_t>(1, 2 * job.source.frameRate.num / job.source.frameRate.den);
          for (std::int64_t f = 0; f == 0 || f < dec.frameCount(); f += step) {
            keys.push_back(f);
          }
        }
      }
      {
        const std::lock_guard lock(mutex_);
        Media& m = media_[job.mediaKey];
        m.keyframes = std::move(keys);
        m.ready = true;
        m.loading = false;
      }
      if (ready_) {
        ready_();
      }
      continue;
    }

    const fs::path file = cacheDir_ / (job.thumbKey + ".jpg");
    int w = 0;
    int h = 0;
    bool ok = false;
    bool fromDisk = false;
    std::error_code ec;
    if (fs::exists(file, ec) && readJpeg(file, &rgba, &w, &h)) {
      ok = true;
      fromDisk = true;
    } else if (openSource() && dec.width() > 0 && dec.height() > 0 && dec.seek(job.frame)) {
      std::int64_t index = -1;
      while (dec.decodeNext(&index) && index < job.frame) {
      }
      w = kWidth;
      h = std::max(
          2, static_cast<int>(static_cast<std::int64_t>(kWidth) * dec.height() / dec.width()) & ~1);
      ok = index >= job.frame && dec.readRgba(w, h, &rgba);
      if (ok) {
        fs::create_directories(cacheDir_, ec);
        writeJpeg(file, rgba, w, h);  // sem disco: fica só na memória
      }
    }
    {
      const std::lock_guard lock(mutex_);
      const auto it = thumbs_.find(job.thumbKey);
      if (it != thumbs_.end()) {
        Thumb& t = it->second;
        t.pending = false;
        t.failed = !ok;
        if (ok) {
          t.rgba = std::move(rgba);
          rgba = {};
          t.width = w;
          t.height = h;
        }
      }
      if (ok) {
        ++(fromDisk ? loaded_ : generated_);
      }
    }
    if (ready_) {
      ready_();
    }
  }
}

bool ThumbnailCache::writeJpeg(const fs::path& file, const std::vector<std::uint8_t>& rgba,
                               int width, int height) {
  const AVCodec* codec = avcodec_find_encoder(AV_CODEC_ID_MJPEG);
  if (codec == nullptr || rgba.size() < static_cast<std::size_t>(width) * height * 4) {
    return false;
  }
  AVCodecContext* ctx = avcodec_alloc_context3(codec);
  AVFrame* frame = av_frame_alloc();
  AVPacket* pkt = av_packet_alloc();
  bool ok = false;
  if (ctx != nullptr && frame != nullptr && pkt != nullptr) {
    ctx->width = width;
    ctx->height = height;
    ctx->time_base = {1, 25};
    ctx->pix_fmt = AV_PIX_FMT_YUV420P;
    ctx->color_range = AVCOL_RANGE_JPEG;
    ctx->flags |= AV_CODEC_FLAG_QSCALE;
    ctx->global_quality = FF_QP2LAMBDA * 4;
    frame->format = ctx->pix_fmt;
    frame->width = width;
    frame->height = height;
    frame->quality = ctx->global_quality;
    const std::uint8_t* src[4] = {rgba.data(), nullptr, nullptr, nullptr};
    const int srcStride[4] = {width * 4, 0, 0, 0};
    if (avcodec_open2(ctx, codec, nullptr) >= 0 && av_frame_get_buffer(frame, 0) >= 0 &&
        convert(src, srcStride, AV_PIX_FMT_RGBA, frame->data, frame->linesize, AV_PIX_FMT_YUV420P,
                width, height) &&
        avcodec_send_frame(ctx, frame) >= 0 && avcodec_send_frame(ctx, nullptr) >= 0 &&
        avcodec_receive_packet(ctx, pkt) >= 0) {
      // Grava inteiro e troca: um JPEG pela metade nunca fica no cache.
      const fs::path part = fs::path(file).concat(L".parte");
      {
        std::ofstream out(part, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(pkt->data), pkt->size);
        ok = out.good();
      }
      std::error_code ec;
      if (ok) {
        fs::rename(part, file, ec);
        ok = !ec;
      }
      if (!ok) {
        fs::remove(part, ec);
      }
    }
  }
  av_packet_free(&pkt);
  av_frame_free(&frame);
  avcodec_free_context(&ctx);
  return ok;
}

bool ThumbnailCache::readJpeg(const fs::path& file, std::vector<std::uint8_t>* rgba, int* width,
                              int* height) {
  std::ifstream in(file, std::ios::binary);
  std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(in)),
                                  std::istreambuf_iterator<char>());
  if (bytes.empty()) {
    return false;
  }
  const AVCodec* codec = avcodec_find_decoder(AV_CODEC_ID_MJPEG);
  if (codec == nullptr) {
    return false;
  }
  AVCodecContext* ctx = avcodec_alloc_context3(codec);
  AVFrame* frame = av_frame_alloc();
  AVPacket* pkt = av_packet_alloc();
  bool ok = false;
  if (ctx != nullptr && frame != nullptr && pkt != nullptr &&
      avcodec_open2(ctx, codec, nullptr) >= 0 &&
      av_new_packet(pkt, static_cast<int>(bytes.size())) >= 0) {
    std::copy(bytes.begin(), bytes.end(), pkt->data);
    if (avcodec_send_packet(ctx, pkt) >= 0 && avcodec_send_packet(ctx, nullptr) >= 0 &&
        avcodec_receive_frame(ctx, frame) >= 0 && frame->width > 0 && frame->height > 0 &&
        frame->width <= 4 * kWidth && frame->height <= 4 * kWidth) {
      *width = frame->width;
      *height = frame->height;
      rgba->resize(static_cast<std::size_t>(frame->width) * frame->height * 4);
      std::uint8_t* dst[4] = {rgba->data(), nullptr, nullptr, nullptr};
      const int dstStride[4] = {frame->width * 4, 0, 0, 0};
      ok = convert(frame->data, frame->linesize, static_cast<AVPixelFormat>(frame->format), dst,
                   dstStride, AV_PIX_FMT_RGBA, frame->width, frame->height);
    }
  }
  av_packet_free(&pkt);
  av_frame_free(&frame);
  avcodec_free_context(&ctx);
  return ok;
}

}  // namespace naar::video
