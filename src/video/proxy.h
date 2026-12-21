#pragma once

// Proxies (etapa 8, seção 7): cópia leve de um vídeo para editar sem pesar.
// MJPEG intra em metade da resolução, com o áudio copiado sem recodificar e
// os mesmos instantes de cada quadro, em <Projeto>_dados/proxies/. O preview
// lê o proxy quando o botão global pede; a exportação lê sempre o original.
//
// A geração roda numa thread de fundo de baixa prioridade, um arquivo por vez,
// e nunca segura nada que a interface espere.

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace naar::video {

// O que a sonda achou do fluxo de vídeo.
struct ProxyProbe {
  int width = 0;
  int height = 0;
  std::string codec;     // nome do FFmpeg: "hevc", "av1", "h264"...
  bool longGop = false;  // quadros entre os quadros-chave
};

// Lê o cabeçalho e os primeiros pacotes do fluxo `stream` (índice no arquivo).
bool probeProxy(const std::filesystem::path& file, int stream, ProxyProbe* out, std::string* error);
// Automático: maior que 1080p, ou HEVC/AV1 de GOP longo.
bool wantsProxy(const ProxyProbe& probe);

struct ProxyJob {
  std::uint64_t key = 0;  // quem pediu (a mídia)
  std::filesystem::path source;
  int stream = 0;                // fluxo de vídeo no arquivo
  std::filesystem::path output;  // .mov (MOV, ou MP4 com áudio FLAC/Opus)
};

// Gera o proxy nesta thread. progress: 0..1. Cancelado: false e *error vazio.
// Grava num .part e renomeia no fim: o proxy pela metade nunca aparece.
bool makeProxy(const ProxyJob& job, const std::atomic<bool>& cancel, std::atomic<double>* progress,
               std::string* error);

class ProxyMaker {
 public:
  enum class State : std::uint8_t { Queued, Running, Done, Failed };
  struct Status {
    std::uint64_t key = 0;
    State state = State::Queued;
    double progress = 0.0;
    std::string error;
    std::filesystem::path output;
  };

  // wake: chamado (na thread de fundo) quando um estado muda.
  explicit ProxyMaker(std::function<void()> wake = {});
  ~ProxyMaker();
  ProxyMaker(const ProxyMaker&) = delete;
  ProxyMaker& operator=(const ProxyMaker&) = delete;

  // Põe na fila (de novo, se já falhou). Um pedido igual em andamento fica.
  void request(ProxyJob job);
  void cancel(std::uint64_t key);
  std::vector<Status> status() const;
  bool busy() const;

 private:
  void run(const std::stop_token& stop);

  std::function<void()> wake_;
  mutable std::mutex mutex_;
  std::condition_variable_any changed_;
  std::deque<ProxyJob> queue_;
  std::map<std::uint64_t, Status> status_;
  std::uint64_t running_ = 0;
  std::atomic<bool> cancelRunning_{false};
  std::atomic<double> progress_{0.0};
  std::jthread thread_;
};

}  // namespace naar::video
