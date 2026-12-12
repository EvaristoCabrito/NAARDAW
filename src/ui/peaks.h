#pragma once

// Picos para a forma de onda (seção 10): três níveis, com 256, 2048 e 16384
// amostras por ponto, calculados numa thread de baixa prioridade e guardados
// em %LOCALAPPDATA%\NAAR\peaks\ para a próxima abertura.

#include <array>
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

namespace naar::ui {

struct Peaks {
  static constexpr std::array<int, 3> kLevels = {256, 2048, 16384};

  int sampleRate = 0;  // taxa do arquivo
  int channels = 0;    // 1 ou 2
  std::int64_t frames = 0;
  // Por nível: pontos intercalados [min, max] por canal, em int16.
  std::array<std::vector<std::int16_t>, 3> data;

  std::int64_t points(int level) const {
    return static_cast<std::int64_t>(data[static_cast<std::size_t>(level)].size()) / (2 * channels);
  }
  // Mínimo e máximo do canal entre os quadros [from, to), em -1..1.
  void range(int channel, std::int64_t from, std::int64_t to, float* lo, float* hi) const;
};

class PeakCache {
 public:
  PeakCache(std::filesystem::path cacheDir, std::function<void()> ready);
  ~PeakCache();
  PeakCache(const PeakCache&) = delete;
  PeakCache& operator=(const PeakCache&) = delete;

  // Picos do fluxo de áudio `stream` do arquivo; nullptr enquanto calcula.
  // O hash rápido da mídia identifica o arquivo no cache do disco.
  std::shared_ptr<const Peaks> get(const std::string& path, int stream, std::uint64_t quickHash);

  // Calcula na hora (testes e ferramentas).
  static std::shared_ptr<Peaks> compute(const std::string& path, int stream, std::string* error);
  static bool save(const Peaks& peaks, const std::filesystem::path& file);
  static std::shared_ptr<Peaks> load(const std::filesystem::path& file);

 private:
  struct Job {
    std::string key;
    std::string path;
    int stream = 0;
    std::filesystem::path cacheFile;
  };
  void run();

  std::filesystem::path cacheDir_;
  std::function<void()> ready_;
  std::mutex mutex_;
  std::condition_variable wake_;
  std::deque<Job> queue_;
  std::map<std::string, std::shared_ptr<const Peaks>> done_;
  std::map<std::string, bool> requested_;
  bool quit_ = false;
  std::thread thread_;
};

}  // namespace naar::ui
