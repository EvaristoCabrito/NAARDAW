#include "h264_writer.h"

#include <algorithm>
#include <bit>

namespace naar::testmedia {
namespace {

// Bits de um RBSP, do mais significativo para o menos.
class BitWriter {
 public:
  void bit(unsigned b) {
    cur_ = static_cast<std::uint8_t>((cur_ << 1) | (b & 1u));
    if (++count_ == 8) {
      out_.push_back(cur_);
      cur_ = 0;
      count_ = 0;
    }
  }
  void u(std::uint32_t value, int bits) {
    for (int i = bits - 1; i >= 0; --i) {
      bit((value >> i) & 1u);
    }
  }
  // Exp-Golomb sem sinal.
  void ue(std::uint32_t value) {
    const std::uint64_t x = std::uint64_t{value} + 1;
    const int len = std::bit_width(x);
    u(0, len - 1);
    for (int i = len - 1; i >= 0; --i) {
      bit(static_cast<unsigned>((x >> i) & 1u));
    }
  }
  void se(int value) {
    ue(value <= 0 ? static_cast<std::uint32_t>(-2 * value)
                  : static_cast<std::uint32_t>(2 * value - 1));
  }
  void alignZero() {
    while (count_ != 0) {
      bit(0);
    }
  }
  void byte(std::uint8_t b) { u(b, 8); }
  void trailing() {
    bit(1);
    alignZero();
  }
  const std::vector<std::uint8_t>& bytes() const { return out_; }

 private:
  std::vector<std::uint8_t> out_;
  std::uint8_t cur_ = 0;
  int count_ = 0;
};

// NAL em Annex B, com os bytes de prevenção de emulação.
void appendNal(std::vector<std::uint8_t>& dst, int refIdc, int type,
               const std::vector<std::uint8_t>& rbsp) {
  dst.insert(dst.end(), {0, 0, 0, 1, static_cast<std::uint8_t>((refIdc << 5) | type)});
  int zeros = 0;
  for (const std::uint8_t b : rbsp) {
    if (zeros >= 2 && b <= 3) {
      dst.push_back(3);
      zeros = 0;
    }
    dst.push_back(b);
    zeros = b == 0 ? zeros + 1 : 0;
  }
}

// Nível pela tabela A-1: tamanho do quadro e macroblocos por segundo.
int levelFor(int mbW, int mbH, int fpsNum, int fpsDen) {
  const std::int64_t fs = std::int64_t{mbW} * mbH;
  const std::int64_t mbps = (fs * fpsNum + fpsDen - 1) / fpsDen;
  if (fs <= 8192 && mbps <= 245760) {
    return 40;
  }
  if (fs <= 8704 && mbps <= 522240) {
    return 42;
  }
  if (fs <= 22080 && mbps <= 589824) {
    return 50;
  }
  if (fs <= 36864 && mbps <= 983040) {
    return 51;
  }
  return 52;
}

// coeff_token com TotalCoeff = 0 (tabela 9-5), pelo nC dos vizinhos.
void zeroCoeffToken(BitWriter& b, int nC) {
  if (nC < 2) {
    b.u(1, 1);
  } else if (nC < 4) {
    b.u(3, 2);
  } else if (nC < 8) {
    b.u(15, 4);
  } else {
    b.u(3, 6);
  }
}

}  // namespace

H264Writer::H264Writer(const H264Config& config)
    : config_(config),
      mbW_((config.width + 15) / 16),
      mbH_((config.height + 15) / 16),
      noise_(config.seed) {
  config_.gop = std::max(config_.gop, 1);
}

std::vector<std::uint8_t> H264Writer::headers() const {
  std::vector<std::uint8_t> out;
  BitWriter s;
  s.u(66, 8);  // Baseline
  s.u(1, 1);   // constraint_set0: Baseline restrito
  s.u(1, 1);   // constraint_set1
  s.u(0, 4);   // constraint_set2..5
  s.u(0, 2);
  s.u(static_cast<std::uint32_t>(levelFor(mbW_, mbH_, config_.fpsNum, config_.fpsDen)), 8);
  s.ue(0);   // seq_parameter_set_id
  s.ue(12);  // log2_max_frame_num_minus4: frame_num de 16 bits
  s.ue(2);   // pic_order_cnt_type 2: ordem = decodificação
  s.ue(1);   // max_num_ref_frames
  s.u(0, 1);
  s.ue(static_cast<std::uint32_t>(mbW_ - 1));
  s.ue(static_cast<std::uint32_t>(mbH_ - 1));
  s.u(1, 1);  // frame_mbs_only_flag
  s.u(1, 1);  // direct_8x8_inference_flag
  const int cropRight = (mbW_ * 16 - config_.width) / 2;
  const int cropBottom = (mbH_ * 16 - config_.height) / 2;
  if (cropRight > 0 || cropBottom > 0) {
    s.u(1, 1);
    s.ue(0);
    s.ue(static_cast<std::uint32_t>(cropRight));
    s.ue(0);
    s.ue(static_cast<std::uint32_t>(cropBottom));
  } else {
    s.u(0, 1);
  }
  s.u(1, 1);  // vui_parameters_present_flag
  s.u(0, 1);  // aspect_ratio_info_present_flag
  s.u(0, 1);  // overscan_info_present_flag
  s.u(1, 1);  // video_signal_type_present_flag
  s.u(5, 3);  // video_format: não especificado
  s.u(0, 1);  // faixa limitada
  s.u(1, 1);  // colour_description_present_flag
  s.u(1, 8);  // BT.709
  s.u(1, 8);
  s.u(1, 8);
  s.u(0, 1);  // chroma_loc_info_present_flag
  s.u(1, 1);  // timing_info_present_flag
  s.u(static_cast<std::uint32_t>(config_.fpsDen), 32);
  s.u(static_cast<std::uint32_t>(config_.fpsNum) * 2, 32);
  s.u(1, 1);  // fixed_frame_rate_flag
  s.u(0, 1);  // nal_hrd
  s.u(0, 1);  // vcl_hrd
  s.u(0, 1);  // pic_struct_present_flag
  s.u(1, 1);  // bitstream_restriction_flag: sem reordenação
  s.u(1, 1);
  s.ue(0);
  s.ue(0);
  s.ue(16);
  s.ue(16);
  s.ue(0);  // max_num_reorder_frames
  s.ue(1);  // max_dec_frame_buffering
  s.trailing();
  appendNal(out, 3, 7, s.bytes());

  BitWriter p;
  p.ue(0);    // pic_parameter_set_id
  p.ue(0);    // seq_parameter_set_id
  p.u(0, 1);  // CAVLC
  p.u(0, 1);
  p.ue(0);  // num_slice_groups_minus1
  p.ue(0);
  p.ue(0);
  p.u(0, 1);
  p.u(0, 2);
  p.se(0);  // pic_init_qp_minus26
  p.se(0);
  p.se(0);
  p.u(1, 1);  // deblocking_filter_control_present_flag
  p.u(0, 1);  // constrained_intra_pred_flag
  p.u(0, 1);
  p.trailing();
  appendNal(out, 3, 8, p.bytes());
  return out;
}

std::vector<std::uint8_t> H264Writer::encode(std::uint8_t background, std::uint32_t code,
                                             bool* key) {
  const bool idr = index_ % config_.gop == 0;
  if (idr) {
    frameNum_ = 0;
  }
  // Modo plano com fundo novo: o quadro é pintado de novo, todo intra.
  const bool repaint = idr || (!config_.texture && background != lastBackground_);
  BitWriter b;
  b.ue(0);              // first_mb_in_slice
  b.ue(idr ? 7u : 5u);  // I ou P, todos os slices do quadro
  b.ue(0);              // pic_parameter_set_id
  b.u(frameNum_ & 0xFFFFu, 16);
  if (idr) {
    b.ue(idrId_++ & 0xFFFFu);
    b.u(0, 1);  // no_output_of_prior_pics_flag
    b.u(0, 1);  // long_term_reference_flag
  } else {
    b.u(0, 1);  // num_ref_idx_active_override_flag
    b.u(0, 1);  // ref_pic_list_modification_flag_l0
    b.u(0, 1);  // adaptive_ref_pic_marking_mode_flag
  }
  b.se(0);  // slice_qp_delta
  b.ue(1);  // disable_deblocking_filter_idc: sem filtro

  enum class Kind : std::uint8_t { Skip, Pcm, Noise, Dc, Vertical, Inter };
  // Por macrobloco já escrito: TotalCoeff dos blocos de luma (nC dos
  // vizinhos) e o vetor (predição dos vizinhos; ref -1 = intra).
  struct Info {
    int coeffs = 0;
    int ref = -1;
    int mvx = 0;
    int mvy = 0;
  };
  std::vector<Info> info(static_cast<std::size_t>(mbW_) * static_cast<std::size_t>(mbH_));
  const auto at = [&](int x, int y) {
    return static_cast<std::size_t>(y) * static_cast<std::size_t>(mbW_) +
           static_cast<std::size_t>(x);
  };
  std::uint32_t skipRun = 0;
  const std::uint32_t intraBase = idr ? 0u : 5u;  // tipos intra num slice P
  for (int y = 0; y < mbH_; ++y) {
    for (int x = 0; x < mbW_; ++x) {
      const bool last = y == mbH_ - 1;
      Kind kind = Kind::Dc;
      std::uint8_t value = background;
      if (last && x < kCodeBits) {
        kind = Kind::Pcm;
        value = ((code >> x) & 1u) != 0 ? kCodeOne : kCodeZero;
      } else if (!repaint) {
        kind = config_.texture ? Kind::Inter : Kind::Skip;
      } else if (config_.texture && x % 2 == 0 && y % 2 == 0) {
        kind = Kind::Noise;
      } else if (x == 0 && y == 0) {
        kind = Kind::Pcm;  // dá o valor; os outros o preveem
      } else if (last) {
        kind = Kind::Vertical;  // depois do código: copia a fileira de cima
      }
      Info& self = info[at(x, y)];
      if (kind == Kind::Skip) {
        self.ref = 0;  // P_Skip: vetor zero (todos os vizinhos também têm zero)
        ++skipRun;
        continue;
      }
      if (!idr) {
        b.ue(skipRun);
        skipRun = 0;
      }
      if (kind == Kind::Pcm || kind == Kind::Noise) {
        b.ue(intraBase + 25);
        b.alignZero();
        for (int i = 0; i < 256; ++i) {
          if (kind == Kind::Noise) {
            noise_ = noise_ * 1664525u + 1013904223u;
            b.byte(static_cast<std::uint8_t>(32 + ((noise_ >> 24) % 192)));
          } else {
            b.byte(value);
          }
        }
        for (int i = 0; i < 128; ++i) {
          b.byte(128);
        }
        self.coeffs = 16;
        continue;
      }
      if (kind == Kind::Inter) {
        // P_L0_16x16 sem resíduo; mvd = vetor - predição (8.4.1.3).
        const auto neighbor = [&](int nx, int ny, bool* avail) {
          *avail = nx >= 0 && ny >= 0 && nx < mbW_;
          return *avail ? info[at(nx, ny)] : Info{};
        };
        bool hasA = false;
        bool hasB = false;
        bool hasC = false;
        Info a = neighbor(x - 1, y, &hasA);
        Info bb = neighbor(x, y - 1, &hasB);
        Info c = neighbor(x + 1, y - 1, &hasC);
        if (!hasC) {
          c = neighbor(x - 1, y - 1, &hasC);
        }
        if (!hasB && !hasC && hasA) {
          bb = a;
          c = a;
        }
        const int matches = (a.ref == 0 ? 1 : 0) + (bb.ref == 0 ? 1 : 0) + (c.ref == 0 ? 1 : 0);
        int px = 0;
        int py = 0;
        if (matches == 1) {
          const Info& only = a.ref == 0 ? a : (bb.ref == 0 ? bb : c);
          px = only.mvx;
          py = only.mvy;
        } else {
          const auto median = [](int p, int q, int r) {
            return std::max(std::min(p, q), std::min(std::max(p, q), r));
          };
          px = median(a.mvx, bb.mvx, c.mvx);
          py = median(a.mvy, bb.mvy, c.mvy);
        }
        b.ue(0);  // mb_type P_L0_16x16 (ref_idx_l0 implícito: uma referência)
        b.se(config_.mvx - px);
        b.se(config_.mvy - py);
        b.ue(0);  // coded_block_pattern 0 (codeNum 0 em inter)
        self.ref = 0;
        self.mvx = config_.mvx;
        self.mvy = config_.mvy;
        continue;
      }
      // Intra 16x16 sem resíduo: 1 + modo (0 vertical, 2 DC).
      b.ue(intraBase + (kind == Kind::Vertical ? 1u : 3u));
      b.ue(0);  // intra_chroma_pred_mode: DC
      b.se(0);  // mb_qp_delta
      const bool left = x > 0;
      const bool top = y > 0;
      const int nA = left ? info[at(x - 1, y)].coeffs : 0;
      const int nB = top ? info[at(x, y - 1)].coeffs : 0;
      const int nC = left && top ? (nA + nB + 1) >> 1 : (left ? nA : nB);
      zeroCoeffToken(b, nC);  // Intra16x16DCLevel vazio
    }
  }
  if (skipRun > 0) {
    b.ue(skipRun);
  }
  b.trailing();

  std::vector<std::uint8_t> out;
  appendNal(out, idr ? 3 : 2, idr ? 5 : 1, b.bytes());
  frameNum_ = (frameNum_ + 1) & 0xFFFFu;
  lastBackground_ = background;
  ++index_;
  *key = idr;
  return out;
}

}  // namespace naar::testmedia