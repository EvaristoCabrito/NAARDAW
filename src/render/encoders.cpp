#include "render/encoders.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/frame.h>
#include <libavutil/log.h>
}

#include <array>
#include <cstring>
#include <mutex>

#include "core/log.h"

namespace naar::render {
namespace {

// Abre o codificador e codifica um quadro preto de 640x360.
bool works(const char* name) {
  const AVCodec* codec = avcodec_find_encoder_by_name(name);
  if (codec == nullptr) {
    return false;
  }
  AVCodecContext* ctx = avcodec_alloc_context3(codec);
  AVFrame* frame = av_frame_alloc();
  AVPacket* packet = av_packet_alloc();
  bool ok = false;
  if (ctx != nullptr && frame != nullptr && packet != nullptr) {
    ctx->width = 640;
    ctx->height = 360;
    ctx->pix_fmt = AV_PIX_FMT_NV12;
    ctx->time_base = AVRational{1, 30};
    ctx->framerate = AVRational{30, 1};
    ctx->bit_rate = 2'000'000;
    if (avcodec_open2(ctx, codec, nullptr) >= 0) {
      frame->format = AV_PIX_FMT_NV12;
      frame->width = ctx->width;
      frame->height = ctx->height;
      if (av_frame_get_buffer(frame, 0) >= 0) {
        for (int y = 0; y < frame->height; ++y) {
          std::memset(frame->data[0] + static_cast<std::ptrdiff_t>(y) * frame->linesize[0], 16,
                      static_cast<std::size_t>(frame->width));
        }
        for (int y = 0; y < frame->height / 2; ++y) {
          std::memset(frame->data[1] + static_cast<std::ptrdiff_t>(y) * frame->linesize[1], 128,
                      static_cast<std::size_t>(frame->width));
        }
        frame->pts = 0;
        if (avcodec_send_frame(ctx, frame) >= 0 && avcodec_send_frame(ctx, nullptr) >= 0) {
          while (avcodec_receive_packet(ctx, packet) >= 0) {
            ok = ok || packet->size > 0;
            av_packet_unref(packet);
          }
        }
      }
    }
  }
  av_packet_free(&packet);
  av_frame_free(&frame);
  avcodec_free_context(&ctx);
  return ok;
}

EncoderChoice pick(const std::array<const char*, 4>& names) {
  // Os três primeiros são de hardware; o último, o do Media Foundation.
  for (std::size_t i = 0; i < names.size(); ++i) {
    if (works(names[i])) {
      return {names[i], i + 1 < names.size()};
    }
  }
  return {};
}

}  // namespace

const EncoderSupport& detectEncoders() {
  static std::once_flag once;
  static EncoderSupport support;
  std::call_once(once, [] {
    // Os candidatos que não existem na máquina reclamam no log do FFmpeg.
    const int level = av_log_get_level();
    av_log_set_level(AV_LOG_QUIET);
    support.h264 = pick({"h264_nvenc", "h264_amf", "h264_qsv", "h264_mf"});
    support.hevc = pick({"hevc_nvenc", "hevc_amf", "hevc_qsv", "hevc_mf"});
    av_log_set_level(level);
    log::info("Exportação: H.264 {}, HEVC {}",
              support.h264.name.empty() ? "nenhum" : support.h264.name,
              support.hevc.name.empty() ? "nenhum" : support.hevc.name);
  });
  return support;
}

}  // namespace naar::render
