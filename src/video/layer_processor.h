#pragma once

// Camadas que passam pela CPU antes da composição (etapa 8, seções 7 e 8): um
// clip com efeitos OFX, um gerador OFX e uma transição OFX. O preview faz
// isso numa thread por camada, à frente do relógio, e guarda o resultado no
// cache de quadros; a exportação faz quadro a quadro.
//
// Ordem de uma camada (seção 7): YUV -> RGB na GPU, efeitos OFX na CPU em
// float RGBA, e depois, no compositor, recorte, transformação, opacidade e
// mistura. Na transição OFX, os dois clips já entram posicionados no quadro
// (cada um com a própria transformação e opacidade) e o resultado é a camada.

#include <d3d11.h>
#include <wrl/client.h>

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <tuple>
#include <vector>

#include "core/time.h"
#include "video/compositor.h"
#include "video/effects.h"
#include "video/frame_converter.h"
#include "video/video_decoder.h"
#include "video/video_timeline.h"

struct ID3D11Multithread;

namespace naar::video {

// Leitura em ordem de um fluxo de vídeo: busca só quando o quadro pedido
// está para trás ou depois de um quadro-chave.
class FrameReader {
 public:
  bool open(const std::string& path, int fileStream, const VideoDecoder::Options& options,
            std::string* error);
  // Decodifica até `frame` (o último do arquivo, se passar do fim). false se
  // nenhum quadro saiu.
  bool advanceTo(std::int64_t frame);
  VideoDecoder& decoder() { return decoder_; }
  std::int64_t decoded() const { return decoded_; }
  std::int64_t decodedCount() const { return count_; }

 private:
  VideoDecoder decoder_;
  std::int64_t decoded_ = -1;
  std::int64_t count_ = 0;
};

struct ProcessItem {
  VideoTimeline::Clip clip;  // a camada (transição: o clip de chegada)
  VideoTimeline::Clip from;  // transição OFX: o clip de saída
  bool transition = false;
  int projectWidth = 1920;
  int projectHeight = 1080;
  Rational projectRate{30, 1};
  std::uint64_t key = 0;  // fonte no cache: muda com tudo que muda a imagem
  // VideoTimeline::inputTracks: as entradas extras dos efeitos.
  std::shared_ptr<const std::vector<std::vector<VideoTimeline::Clip>>> inputTracks;

  // Numeração dos quadros da camada: os da fonte (clip), da origem na taxa
  // do projeto (gerador) ou do projeto (transição).
  std::int64_t frameAt(Flicks time) const;
  Flicks timeOf(std::int64_t frame) const;
};

// A camada de uma trilha que precisa da CPU no instante (shot de shotAt()).
// processed: o clip de cima tem efeitos ou é gerador, ou a transição é OFX.
ProcessItem processItem(const VideoTimeline& timeline, const Shot& shot, bool fromSide);
// O shot precisa da CPU: transição OFX, ou o clip (from, ou clip) com efeitos.
bool needsProcessing(const Shot& shot);
std::uint64_t clipHash(const VideoTimeline::Clip& clip);

class LayerProcessor {
 public:
  // strict: um efeito que não carrega é erro (exportação); senão a camada
  // segue sem ele (preview, com aviso no log).
  LayerProcessor(ID3D11Device* device, ID3D11Multithread* lock, bool hardware, EffectHost* host,
                 bool strict);
  ~LayerProcessor();
  LayerProcessor(const LayerProcessor&) = delete;
  LayerProcessor& operator=(const LayerProcessor&) = delete;

  // A imagem da camada no quadro `frame` (numeração de ProcessItem), com as
  // dimensões divididas por div (qualidade do preview). Clip: tamanho da
  // fonte; gerador e transição: tamanho do projeto.
  // next >= 0: o próximo quadro que este processador vai fazer. Num clip de
  // vídeo, ele é decodificado e a leitura da GPU começa enquanto a CPU faz
  // os efeitos deste (D-100).
  bool render(const ProcessItem& item, std::int64_t frame, int div, CpuImage* out,
              std::string* error, std::int64_t next = -1);
  // Copia para dst (B8G8R8A8_UNORM, R32G32B32A32_FLOAT ou, com halfFloat(),
  // R16G16B16A16_FLOAT, do mesmo tamanho).
  bool upload(const CpuImage& image, ID3D11Texture2D* dst, std::string* error);

  // O processador converte float de/para 16 bits (F16C). Sem isso, a leitura
  // da GPU é em float de 32 bits e o cache em BGRA (D-100).
  static bool halfFloat();
  // Formato das camadas com efeitos no cache de quadros.
  static DXGI_FORMAT cacheFormat();

  std::int64_t decodedFrames() const;
  bool hardwareFrames() const { return hardwareFrames_; }
  // Solta o decodificador e as instâncias de um clip que acabou.
  void forget(std::uint64_t clipId);

 private:
  using Texture = Microsoft::WRL::ComPtr<ID3D11Texture2D>;
  struct Surface {
    Texture texture;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> rtv;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv;
  };
  // Clip sem posicionar: a fonte (ou o gerador) com os efeitos.
  bool clipImage(const VideoTimeline::Clip& clip, Flicks time, int div, CpuImage* out,
                 std::string* error);
  // A fonte (quadro do vídeo ou do gerador) e os efeitos dela, em separado.
  bool sourceImage(const VideoTimeline::Clip& clip, Flicks time, int div, CpuImage* out,
                   EffectChain::Frame* frame, std::string* error);
  bool filterImage(const VideoTimeline::Clip& clip, const EffectChain::Frame& frame, Flicks time,
                   int div, CpuImage* base, CpuImage* out, std::string* error);
  // As imagens das entradas extras dos efeitos do clip no instante (contexto
  // geral): o clip que a trilha ligada mostra, com os filtros dele.
  bool inputImages(const VideoTimeline::Clip& clip, Flicks time, int div,
                   std::vector<EffectInputImage>* inputs, std::string* error);
  FrameReader* reader(const VideoTimeline::Clip& clip, std::string* error);
  // Decodifica o quadro do instante e pede a cópia dele à GPU.
  void prefetch(const ProcessItem& item, std::int64_t frame, int div);
  // O clip posicionado num quadro transparente do projeto (transição OFX).
  bool placedImage(const ProcessItem& item, const VideoTimeline::Clip& clip, Flicks time, int div,
                   CpuImage* out, std::string* error);
  EffectChain* chain(const VideoTimeline::Clip& clip, EffectHost::Context context,
                     const ProcessItem* item, std::string* error);
  Surface* surface(int width, int height, DXGI_FORMAT format, bool staging, int slot);
  bool readBack(ID3D11Texture2D* src, int width, int height, CpuImage* out, std::string* error);
  // readBack em duas partes: a cópia para a textura de leitura `slot` (volta
  // logo) e a espera pela GPU com a conversão para a imagem.
  bool copyBack(ID3D11Texture2D* src, int width, int height, int slot, std::string* error);
  bool fetchBack(int width, int height, int slot, CpuImage* out, std::string* error);

  ID3D11Device* device_;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext> ctx_;
  ID3D11Multithread* lock_;
  bool hardware_;
  EffectHost* host_;
  bool strict_;
  FrameConverter converter_;
  Compositor compositor_;
  std::map<std::uint64_t, std::unique_ptr<FrameReader>> readers_;  // por clip
  // Por clip e contexto; nullptr: não carregou (preview segue sem).
  std::map<std::pair<std::uint64_t, int>, std::unique_ptr<EffectChain>> chains_;
  std::map<std::tuple<int, int, int, bool, int>, Surface> surfaces_;
  CpuImage scratch_[3];
  const std::vector<std::vector<VideoTimeline::Clip>>* inputTracks_ = nullptr;
  std::vector<CpuImage> inputImages_;
  CpuImage inputBase_;
  bool hardwareFrames_ = false;
  int uploadSlot_ = 1;  // textura de envio da vez (1, 2 ou 3)
  // Quadro já decodificado e com a cópia pedida à GPU (prefetch).
  struct Staged {
    std::uint64_t clip = 0;
    std::int64_t frame = -1;  // da fonte
    int div = 0;
    int width = 0;
    int height = 0;
    int slot = 0;
  };
  Staged staged_;
  int stageSlot_ = 4;           // texturas de leitura do prefetch: 4 e 5
  std::int64_t forgotten_ = 0;  // quadros decodificados pelos leitores já soltos
};

}  // namespace naar::video
