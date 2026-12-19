#pragma once

// Miniaturas dos clips de vídeo (seção 10): JPEG de 160 px de largura, um por
// quadro-chave, gerados numa thread de baixa prioridade (decodificação por
// software, sem disputar a GPU com o preview) e guardados no disco para a
// próxima abertura. A textura de cada um é criada na thread da interface.

#include <d3d11.h>
#include <wrl/client.h>

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "core/time.h"

namespace naar::video {

class ThumbnailCache {
 public:
  static constexpr int kWidth = 160;

  // ready: chamado (de outra thread) quando uma miniatura fica pronta.
  ThumbnailCache(std::filesystem::path cacheDir, std::function<void()> ready);
  ~ThumbnailCache();
  ThumbnailCache(const ThumbnailCache&) = delete;
  ThumbnailCache& operator=(const ThumbnailCache&) = delete;

  // Thread da interface. nullptr solta as texturas (perda do dispositivo).
  void setDevice(ID3D11Device* device);

  struct Source {
    std::string path;
    int stream = 0;  // índice do fluxo no arquivo
    std::uint64_t quickHash = 0;
    Rational frameRate{0, 1};
  };
  struct Image {
    ID3D11ShaderResourceView* srv = nullptr;  // válido até o próximo get/setDevice
    int width = 0;
    int height = 0;
  };
  // Miniatura do quadro-chave em ou antes de `sourceTime`; srv nulo enquanto
  // gera (pede e devolve logo). Thread da interface.
  Image get(const Source& source, Flicks sourceTime);

  // Para os testes: miniaturas geradas e lidas do disco desde a criação.
  std::uint64_t generated() const;
  std::uint64_t loadedFromDisk() const;

  // JPEG (MJPEG do FFmpeg, faixa cheia) de uma imagem RGBA.
  static bool writeJpeg(const std::filesystem::path& file, const std::vector<std::uint8_t>& rgba,
                        int width, int height);
  static bool readJpeg(const std::filesystem::path& file, std::vector<std::uint8_t>* rgba,
                       int* width, int* height);

 private:
  struct Media {
    bool loading = false;
    bool ready = false;
    std::vector<std::int64_t> keyframes;
  };
  struct Thumb {
    std::vector<std::uint8_t> rgba;  // até virar textura
    int width = 0;
    int height = 0;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv;
    std::uint64_t lastUse = 0;
    bool pending = false;
    bool failed = false;
  };
  struct Job {
    std::string mediaKey;
    std::string thumbKey;  // vazio: só ler os quadros-chave
    Source source;
    std::int64_t frame = 0;
  };
  static std::string mediaKeyOf(const Source& s);
  void run();
  void evict();

  std::filesystem::path cacheDir_;
  std::function<void()> ready_;
  Microsoft::WRL::ComPtr<ID3D11Device> device_;
  mutable std::mutex mutex_;
  std::condition_variable wake_;
  std::deque<Job> queue_;
  std::map<std::string, Media> media_;
  std::map<std::string, Thumb> thumbs_;
  std::uint64_t useClock_ = 0;
  std::uint64_t generated_ = 0;
  std::uint64_t loaded_ = 0;
  bool quit_ = false;
  std::thread thread_;
};

}  // namespace naar::video
