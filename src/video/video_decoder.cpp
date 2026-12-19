#include "video/video_decoder.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_d3d11va.h>
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>
}

#include <algorithm>
#include <array>
#include <format>
#include <vector>

#include "platform/win/d3d11_device.h"

namespace naar::video {
namespace {

std::string averror(int code) {
  std::array<char, AV_ERROR_MAX_STRING_SIZE> buf{};
  av_strerror(code, buf.data(), buf.size());
  return std::string(buf.data());
}

// FFmpeg usa a seção crítica do dispositivo ao redor das suas chamadas no
// contexto imediato: as sequências da decodificação não se misturam com as
// da interface (seção 7).
void lockDevice(void* ctx) {
  static_cast<ID3D11Multithread*>(ctx)->Enter();
}
void unlockDevice(void* ctx) {
  static_cast<ID3D11Multithread*>(ctx)->Leave();
}

// D3D11VA só nos formatos que o conversor lê em dois planos (4:2:0).
bool hardwareFormat(int format) {
  return format == AV_PIX_FMT_NONE || format == AV_PIX_FMT_YUV420P ||
         format == AV_PIX_FMT_YUVJ420P || format == AV_PIX_FMT_YUV420P10LE ||
         format == AV_PIX_FMT_NV12 || format == AV_PIX_FMT_P010LE;
}

AVPixelFormat chooseFormat(AVCodecContext* ctx, const AVPixelFormat* formats) {
  const bool wantHardware = ctx->hw_device_ctx != nullptr;
  for (const AVPixelFormat* f = formats; *f != AV_PIX_FMT_NONE; ++f) {
    if (*f == AV_PIX_FMT_D3D11 && wantHardware) {
      return *f;
    }
  }
  // Sem D3D11 na lista (perfil que a GPU não faz): o primeiro por software.
  for (const AVPixelFormat* f = formats; *f != AV_PIX_FMT_NONE; ++f) {
    const AVPixFmtDescriptor* d = av_pix_fmt_desc_get(*f);
    if (d != nullptr && (d->flags & AV_PIX_FMT_FLAG_HWACCEL) == 0) {
      return *f;
    }
  }
  return AV_PIX_FMT_NONE;
}

Matrix matrixFor(AVColorSpace space, int height) {
  switch (space) {
    case AVCOL_SPC_BT709:
      return Matrix::Bt709;
    case AVCOL_SPC_BT470BG:
    case AVCOL_SPC_SMPTE170M:
    case AVCOL_SPC_SMPTE240M:
    case AVCOL_SPC_FCC:
      return Matrix::Bt601;
    case AVCOL_SPC_BT2020_NCL:
    case AVCOL_SPC_BT2020_CL:
      return Matrix::Bt2020;
    default:
      // Sem informação: BT.709 em HD, BT.601 em SD (seção 7).
      return height >= 720 ? Matrix::Bt709 : Matrix::Bt601;
  }
}

Transfer transferFor(AVColorTransferCharacteristic trc) {
  if (trc == AVCOL_TRC_SMPTE2084) {
    return Transfer::Pq;
  }
  if (trc == AVCOL_TRC_ARIB_STD_B67) {
    return Transfer::Hlg;
  }
  return Transfer::Sdr;
}

bool isJpegFormat(int format) {
  return format == AV_PIX_FMT_YUVJ420P || format == AV_PIX_FMT_YUVJ422P ||
         format == AV_PIX_FMT_YUVJ444P || format == AV_PIX_FMT_YUVJ440P;
}

// Planos de um formato por software que o conversor lê direto.
struct PlaneLayout {
  ConvertSource::Layout layout = ConvertSource::Layout::ThreePlane;
  bool wide = false;  // 16 bits por amostra
  bool ok = false;
};

PlaneLayout planeLayout(int format) {
  const AVPixFmtDescriptor* d = av_pix_fmt_desc_get(static_cast<AVPixelFormat>(format));
  PlaneLayout p;
  if (d == nullptr ||
      (d->flags & (AV_PIX_FMT_FLAG_HWACCEL | AV_PIX_FMT_FLAG_RGB | AV_PIX_FMT_FLAG_PAL |
                   AV_PIX_FMT_FLAG_BE)) != 0 ||
      d->nb_components != 3) {
    return p;
  }
  const int depth = d->comp[0].depth;
  if (depth > 16 || d->comp[1].depth != depth) {
    return p;
  }
  p.wide = depth > 8;
  if ((d->flags & AV_PIX_FMT_FLAG_PLANAR) == 0) {
    return p;
  }
  if (d->comp[1].plane == 1 && d->comp[2].plane == 1) {
    // NV12, P010: Y + UV entrelaçado.
    p.layout = ConvertSource::Layout::TwoPlane;
    p.ok = d->comp[1].offset == 0;
  } else if (d->comp[1].plane == 1 && d->comp[2].plane == 2) {
    p.layout = ConvertSource::Layout::ThreePlane;
    p.ok = true;
  }
  return p;
}

}  // namespace

struct VideoDecoder::Impl {
  AVFormatContext* fmt = nullptr;
  AVCodecContext* codec = nullptr;
  AVBufferRef* hwDevice = nullptr;
  AVPacket* packet = nullptr;
  AVFrame* frame = nullptr;
  AVFrame* rgba = nullptr;
  SwsContext* sws = nullptr;
  AVStream* stream = nullptr;
  int streamIndex = -1;
  Rational rate{0, 1};
  std::int64_t startPts = 0;
  std::int64_t count = 0;
  std::int64_t next = 0;
  bool flushed = false;
  bool end = false;
  bool hdr = false;
  bool hardwareLast = false;
  bool hasFrame = false;
  ID3D11Device* device = nullptr;
  ID3D11Multithread* lock = nullptr;

  // Cópia do quadro da GPU (o decodificador reusa as superfícies) e suas
  // vistas por plano.
  ComPtr<ID3D11Texture2D> staging;
  DXGI_FORMAT stagingFormat = DXGI_FORMAT_UNKNOWN;
  int stagingW = 0;
  int stagingH = 0;
  ComPtr<ID3D11ShaderResourceView> stagingViews[2];

  // Planos de um quadro por software.
  struct Plane {
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11ShaderResourceView> view;
    int w = 0;
    int h = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  };
  std::array<Plane, 3> planes;

  ~Impl() { close(); }

  void close() {
    sws_freeContext(sws);
    sws = nullptr;
    av_frame_free(&rgba);
    av_frame_free(&frame);
    av_packet_free(&packet);
    avcodec_free_context(&codec);
    av_buffer_unref(&hwDevice);
    if (fmt != nullptr) {
      avformat_close_input(&fmt);
    }
    stream = nullptr;
    streamIndex = -1;
    staging.Reset();
    stagingViews[0].Reset();
    stagingViews[1].Reset();
    for (Plane& p : planes) {
      p = Plane{};
    }
    hasFrame = false;
  }

  std::int64_t frameOf(std::int64_t pts) const {
    const AVRational tb = stream->time_base;
    return av_rescale_rnd(pts - startPts, std::int64_t{tb.num} * rate.num,
                          std::int64_t{tb.den} * rate.den, AV_ROUND_NEAR_INF);
  }
  std::int64_t ptsOf(std::int64_t index) const {
    const AVRational tb = stream->time_base;
    return startPts + av_rescale_rnd(index, std::int64_t{tb.den} * rate.den,
                                     std::int64_t{tb.num} * rate.num, AV_ROUND_DOWN);
  }

  bool setupHardware() {
    hwDevice = av_hwdevice_ctx_alloc(AV_HWDEVICE_TYPE_D3D11VA);
    if (hwDevice == nullptr) {
      return false;
    }
    auto* hw = reinterpret_cast<AVHWDeviceContext*>(hwDevice->data);
    auto* d3d = static_cast<AVD3D11VADeviceContext*>(hw->hwctx);
    d3d->device = device;
    device->AddRef();  // o FFmpeg solta a referência ao liberar o contexto
    if (lock != nullptr) {
      d3d->lock = &lockDevice;
      d3d->unlock = &unlockDevice;
      d3d->lock_ctx = lock;
    }
    if (av_hwdevice_ctx_init(hwDevice) < 0) {
      av_buffer_unref(&hwDevice);
      return false;
    }
    codec->hw_device_ctx = av_buffer_ref(hwDevice);
    return codec->hw_device_ctx != nullptr;
  }

  ColorInfo colorOf(int swFormat) const {
    ColorInfo c;
    c.matrix = matrixFor(frame->colorspace, frame->height);
    c.fullRange = frame->color_range == AVCOL_RANGE_JPEG || isJpegFormat(swFormat);
    c.transfer = transferFor(frame->color_trc);
    if (const AVPixFmtDescriptor* d = av_pix_fmt_desc_get(static_cast<AVPixelFormat>(swFormat))) {
      c.bitDepth = std::clamp<int>(d->comp[0].depth, 8, 16);
      c.msbAligned = d->comp[0].shift > 0;
    }
    return c;
  }

  bool ensureStaging(DXGI_FORMAT format, int w, int h) {
    if (staging && stagingFormat == format && stagingW == w && stagingH == h) {
      return true;
    }
    staging.Reset();
    stagingViews[0].Reset();
    stagingViews[1].Reset();
    D3D11_TEXTURE2D_DESC td{};
    td.Width = static_cast<UINT>(w);
    td.Height = static_cast<UINT>(h);
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = format;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(device->CreateTexture2D(&td, nullptr, &staging))) {
      return false;
    }
    const bool wide = format != DXGI_FORMAT_NV12;
    D3D11_SHADER_RESOURCE_VIEW_DESC vd{};
    vd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    vd.Texture2D.MipLevels = 1;
    vd.Format = wide ? DXGI_FORMAT_R16_UNORM : DXGI_FORMAT_R8_UNORM;
    if (FAILED(device->CreateShaderResourceView(staging.Get(), &vd, &stagingViews[0]))) {
      return false;
    }
    vd.Format = wide ? DXGI_FORMAT_R16G16_UNORM : DXGI_FORMAT_R8G8_UNORM;
    if (FAILED(device->CreateShaderResourceView(staging.Get(), &vd, &stagingViews[1]))) {
      return false;
    }
    stagingFormat = format;
    stagingW = w;
    stagingH = h;
    return true;
  }

  bool uploadPlane(Plane& p, DXGI_FORMAT format, int w, int h, const std::uint8_t* data,
                   int linesize, ID3D11DeviceContext* ctx) {
    if (!p.texture || p.w != w || p.h != h || p.format != format) {
      p = Plane{};
      D3D11_TEXTURE2D_DESC td{};
      td.Width = static_cast<UINT>(w);
      td.Height = static_cast<UINT>(h);
      td.MipLevels = 1;
      td.ArraySize = 1;
      td.Format = format;
      td.SampleDesc.Count = 1;
      td.Usage = D3D11_USAGE_DEFAULT;
      td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
      if (FAILED(device->CreateTexture2D(&td, nullptr, &p.texture)) ||
          FAILED(device->CreateShaderResourceView(p.texture.Get(), nullptr, &p.view))) {
        p = Plane{};
        return false;
      }
      p.w = w;
      p.h = h;
      p.format = format;
    }
    ctx->UpdateSubresource(p.texture.Get(), 0, nullptr, data, static_cast<UINT>(linesize), 0);
    return true;
  }
};

VideoDecoder::VideoDecoder() : impl_(std::make_unique<Impl>()) {}
VideoDecoder::~VideoDecoder() = default;

bool VideoDecoder::open(const std::string& path, int fileStream, const Options& options,
                        std::string* error) {
  close();
  Impl& d = *impl_;
  d.device = options.device;
  d.lock = options.lock;
  int rc = avformat_open_input(&d.fmt, path.c_str(), nullptr, nullptr);
  if (rc < 0) {
    *error = std::format("não foi possível abrir: {}", averror(rc));
    return false;
  }
  rc = avformat_find_stream_info(d.fmt, nullptr);
  if (rc < 0 || fileStream < 0 || fileStream >= static_cast<int>(d.fmt->nb_streams) ||
      d.fmt->streams[fileStream]->codecpar->codec_type != AVMEDIA_TYPE_VIDEO) {
    *error = "fluxo de vídeo não encontrado";
    close();
    return false;
  }
  d.streamIndex = fileStream;
  d.stream = d.fmt->streams[fileStream];
  // Só o fluxo do vídeo é lido do disco.
  for (unsigned i = 0; i < d.fmt->nb_streams; ++i) {
    d.fmt->streams[i]->discard =
        static_cast<int>(i) == fileStream ? AVDISCARD_DEFAULT : AVDISCARD_ALL;
  }
  const AVCodecParameters* par = d.stream->codecpar;
  const AVCodec* dec = avcodec_find_decoder(par->codec_id);
  if (dec == nullptr) {
    *error = "codec de vídeo fora da lista do NAAR";
    close();
    return false;
  }
  d.codec = avcodec_alloc_context3(dec);
  avcodec_parameters_to_context(d.codec, par);
  d.codec->pkt_timebase = d.stream->time_base;
  d.codec->get_format = &chooseFormat;
  bool hardware = false;
  if (options.hardware && d.device != nullptr && hardwareFormat(par->format)) {
    for (int i = 0;; ++i) {
      const AVCodecHWConfig* cfg = avcodec_get_hw_config(dec, i);
      if (cfg == nullptr) {
        break;
      }
      if (cfg->device_type == AV_HWDEVICE_TYPE_D3D11VA &&
          (cfg->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX) != 0) {
        hardware = d.setupHardware();
        break;
      }
    }
  }
  if (hardware) {
    d.codec->thread_count = 1;
    d.codec->extra_hw_frames = 4;
  } else {
    d.codec->thread_count = options.threads;
    d.codec->thread_type = FF_THREAD_FRAME | FF_THREAD_SLICE;
  }
  rc = avcodec_open2(d.codec, dec, nullptr);
  if (rc < 0) {
    *error = std::format("o decodificador não abriu: {}", averror(rc));
    close();
    return false;
  }
  AVRational r = d.stream->avg_frame_rate;
  if (r.num <= 0 || r.den <= 0) {
    r = d.stream->r_frame_rate;
  }
  if (r.num <= 0 || r.den <= 0) {
    *error = "fluxo sem taxa de quadros";
    close();
    return false;
  }
  d.rate = {r.num, r.den};
  d.startPts = d.stream->start_time != AV_NOPTS_VALUE ? d.stream->start_time : 0;
  if (d.stream->duration != AV_NOPTS_VALUE && d.stream->duration > 0) {
    d.count = d.frameOf(d.startPts + d.stream->duration);
  } else if (d.fmt->duration != AV_NOPTS_VALUE && d.fmt->duration > 0) {
    d.count = av_rescale_rnd(d.fmt->duration, r.num, std::int64_t{r.den} * AV_TIME_BASE,
                             AV_ROUND_NEAR_INF);
  }
  d.hdr = transferFor(par->color_trc) != Transfer::Sdr;
  d.packet = av_packet_alloc();
  d.frame = av_frame_alloc();
  d.next = 0;
  d.end = false;
  d.flushed = false;
  return true;
}

void VideoDecoder::close() {
  impl_->close();
}

bool VideoDecoder::isOpen() const {
  return impl_->codec != nullptr;
}

bool VideoDecoder::hardwareFrames() const {
  return impl_->hardwareLast;
}

bool VideoDecoder::hdr() const {
  return impl_->hdr;
}

int VideoDecoder::width() const {
  return impl_->codec != nullptr ? impl_->codec->width : 0;
}

int VideoDecoder::height() const {
  return impl_->codec != nullptr ? impl_->codec->height : 0;
}

Rational VideoDecoder::frameRate() const {
  return impl_->rate;
}

std::int64_t VideoDecoder::frameCount() const {
  return impl_->count;
}

bool VideoDecoder::seek(std::int64_t frame) {
  Impl& d = *impl_;
  if (d.codec == nullptr) {
    return false;
  }
  const int rc = av_seek_frame(d.fmt, d.streamIndex, d.ptsOf(std::max<std::int64_t>(frame, 0)),
                               AVSEEK_FLAG_BACKWARD);
  avcodec_flush_buffers(d.codec);
  d.end = false;
  d.flushed = false;
  d.hasFrame = false;
  d.next = -1;
  return rc >= 0;
}

std::int64_t VideoDecoder::keyframeAtOrBefore(std::int64_t frame) const {
  const Impl& d = *impl_;
  if (d.stream == nullptr || avformat_index_get_entries_count(d.stream) <= 0) {
    return -1;
  }
  const AVIndexEntry* e =
      avformat_index_get_entry_from_timestamp(d.stream, d.ptsOf(frame), AVSEEK_FLAG_BACKWARD);
  return e != nullptr ? d.frameOf(e->timestamp) : -1;
}

std::vector<std::int64_t> VideoDecoder::keyframes() const {
  const Impl& d = *impl_;
  std::vector<std::int64_t> out;
  if (d.stream == nullptr) {
    return out;
  }
  const int n = avformat_index_get_entries_count(d.stream);
  out.reserve(static_cast<std::size_t>(std::max(n, 0)));
  for (int i = 0; i < n; ++i) {
    const AVIndexEntry* e = avformat_index_get_entry(d.stream, i);
    if (e != nullptr && (e->flags & AVINDEX_KEYFRAME) != 0) {
      out.push_back(d.frameOf(e->timestamp));
    }
  }
  std::sort(out.begin(), out.end());
  out.erase(std::unique(out.begin(), out.end()), out.end());
  return out;
}

bool VideoDecoder::readRgba(int width, int height, std::vector<std::uint8_t>* out) {
  Impl& d = *impl_;
  const AVFrame* f = d.frame;
  if (!d.hasFrame || f == nullptr || width <= 0 || height <= 0 || f->format == AV_PIX_FMT_D3D11) {
    return false;
  }
  d.sws = sws_getCachedContext(d.sws, f->width, f->height, static_cast<AVPixelFormat>(f->format),
                               width, height, AV_PIX_FMT_RGBA, SWS_AREA, nullptr, nullptr, nullptr);
  if (d.sws == nullptr) {
    return false;
  }
  out->resize(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4);
  std::uint8_t* dst[4] = {out->data(), nullptr, nullptr, nullptr};
  const int stride[4] = {width * 4, 0, 0, 0};
  return sws_scale(d.sws, f->data, f->linesize, 0, f->height, dst, stride) == height;
}

bool VideoDecoder::decodeNext(std::int64_t* frame) {
  Impl& d = *impl_;
  if (d.codec == nullptr || d.end) {
    return false;
  }
  for (;;) {
    int rc = avcodec_receive_frame(d.codec, d.frame);
    if (rc == 0) {
      std::int64_t ts = d.frame->best_effort_timestamp;
      if (ts == AV_NOPTS_VALUE) {
        ts = d.frame->pts;
      }
      const std::int64_t index =
          ts != AV_NOPTS_VALUE ? d.frameOf(ts) : std::max<std::int64_t>(d.next, 0);
      d.next = index + 1;
      d.hasFrame = true;
      d.hardwareLast = d.frame->format == AV_PIX_FMT_D3D11;
      *frame = index;
      return true;
    }
    if (rc == AVERROR_EOF) {
      d.end = true;
      return false;
    }
    if (rc != AVERROR(EAGAIN)) {
      d.end = true;
      return false;
    }
    if (d.flushed) {
      d.end = true;
      return false;
    }
    rc = av_read_frame(d.fmt, d.packet);
    if (rc < 0) {
      avcodec_send_packet(d.codec, nullptr);  // esvazia o decodificador
      d.flushed = true;
      continue;
    }
    if (d.packet->stream_index == d.streamIndex) {
      rc = avcodec_send_packet(d.codec, d.packet);
      if (rc < 0 && rc != AVERROR(EAGAIN) && rc != AVERROR_INVALIDDATA) {
        av_packet_unref(d.packet);
        d.end = true;
        return false;
      }
    }
    av_packet_unref(d.packet);
  }
}

bool VideoDecoder::atEnd() const {
  return impl_->end;
}

std::int64_t VideoDecoder::nextFrame() const {
  return impl_->next;
}

bool VideoDecoder::render(FrameConverter& converter, ID3D11DeviceContext* ctx,
                          ID3D11RenderTargetView* dst, int width, int height) {
  Impl& d = *impl_;
  if (!d.hasFrame || d.device == nullptr) {
    return false;
  }
  const platform::DeviceLock guard(d.lock);
  AVFrame* f = d.frame;
  ConvertSource src;
  if (f->format == AV_PIX_FMT_D3D11) {
    auto* texture = reinterpret_cast<ID3D11Texture2D*>(f->data[0]);
    const auto slice = static_cast<UINT>(reinterpret_cast<std::intptr_t>(f->data[1]));
    D3D11_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);
    if (desc.Format != DXGI_FORMAT_NV12 && desc.Format != DXGI_FORMAT_P010 &&
        desc.Format != DXGI_FORMAT_P016) {
      return false;
    }
    const int w = (f->width + 1) & ~1;
    const int h = (f->height + 1) & ~1;
    if (!d.ensureStaging(desc.Format, w, h)) {
      return false;
    }
    const D3D11_BOX box{0, 0, 0, static_cast<UINT>(w), static_cast<UINT>(h), 1};
    ctx->CopySubresourceRegion(d.staging.Get(), 0, 0, 0, 0, texture, slice, &box);
    int swFormat = AV_PIX_FMT_NV12;
    if (f->hw_frames_ctx != nullptr) {
      swFormat = reinterpret_cast<AVHWFramesContext*>(f->hw_frames_ctx->data)->sw_format;
    }
    src.layout = ConvertSource::Layout::TwoPlane;
    src.planes[0] = d.stagingViews[0].Get();
    src.planes[1] = d.stagingViews[1].Get();
    src.color = d.colorOf(swFormat);
  } else if (const PlaneLayout pl = planeLayout(f->format); pl.ok) {
    const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(static_cast<AVPixelFormat>(f->format));
    const int cw = AV_CEIL_RSHIFT(f->width, desc->log2_chroma_w);
    const int ch = AV_CEIL_RSHIFT(f->height, desc->log2_chroma_h);
    const DXGI_FORMAT one = pl.wide ? DXGI_FORMAT_R16_UNORM : DXGI_FORMAT_R8_UNORM;
    const DXGI_FORMAT two = pl.wide ? DXGI_FORMAT_R16G16_UNORM : DXGI_FORMAT_R8G8_UNORM;
    bool ok = d.uploadPlane(d.planes[0], one, f->width, f->height, f->data[0], f->linesize[0], ctx);
    if (pl.layout == ConvertSource::Layout::TwoPlane) {
      ok = ok && d.uploadPlane(d.planes[1], two, cw, ch, f->data[1], f->linesize[1], ctx);
    } else {
      ok = ok && d.uploadPlane(d.planes[1], one, cw, ch, f->data[1], f->linesize[1], ctx) &&
           d.uploadPlane(d.planes[2], one, cw, ch, f->data[2], f->linesize[2], ctx);
    }
    if (!ok) {
      return false;
    }
    src.layout = pl.layout;
    for (int i = 0; i < 3; ++i) {
      src.planes[i] = d.planes[static_cast<std::size_t>(i)].view.Get();
    }
    src.color = d.colorOf(f->format);
  } else {
    // RGB, paleta, cinza...: o swscale converte para RGBA.
    d.sws = sws_getCachedContext(d.sws, f->width, f->height, static_cast<AVPixelFormat>(f->format),
                                 f->width, f->height, AV_PIX_FMT_RGBA, SWS_BILINEAR, nullptr,
                                 nullptr, nullptr);
    if (d.sws == nullptr) {
      return false;
    }
    if (d.rgba == nullptr || d.rgba->width != f->width || d.rgba->height != f->height) {
      av_frame_free(&d.rgba);
      d.rgba = av_frame_alloc();
      d.rgba->format = AV_PIX_FMT_RGBA;
      d.rgba->width = f->width;
      d.rgba->height = f->height;
      if (av_frame_get_buffer(d.rgba, 0) < 0) {
        av_frame_free(&d.rgba);
        return false;
      }
    }
    sws_scale(d.sws, f->data, f->linesize, 0, f->height, d.rgba->data, d.rgba->linesize);
    if (!d.uploadPlane(d.planes[0], DXGI_FORMAT_R8G8B8A8_UNORM, f->width, f->height,
                       d.rgba->data[0], d.rgba->linesize[0], ctx)) {
      return false;
    }
    src.layout = ConvertSource::Layout::Rgba;
    src.planes[0] = d.planes[0].view.Get();
  }
  converter.convert(ctx, src, dst, width, height);
  return true;
}

}  // namespace naar::video
