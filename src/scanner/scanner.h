#pragma once

// Varredura de plugins (seção 6).
// - Abertura: lê o cache e NÃO varre. A conferência de arquivos novos roda numa
//   thread de fundo e só abre processos para módulos novos ou alterados.
// - VST3 com Contents/Resources/moduleinfo.json: lido sem carregar a DLL.
// - Sem moduleinfo.json, e todo CLAP: um processo naar-scan.exe por módulo, um
//   de cada vez, com limite de tempo. Travou ou caiu: lista de bloqueio.
// - OFX (etapa 8, seção 8): o mesmo, com Describe e DescribeInContext no
//   processo de varredura; o cache guarda os parâmetros de cada contexto.

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "platform/win/files.h"
#include "scanner/plugin_cache.h"

namespace naar::scanner {

struct ScanConfig {
  std::filesystem::path cacheFile;  // plugins.json
  std::filesystem::path scanExe;    // naar-scan.exe
  // naar-scan32.exe, para módulos de 32 bits; vazio: na pasta x86 ao lado do
  // scanExe (plugins::bridge32Dir).
  std::filesystem::path scanExe32;
  std::vector<std::filesystem::path> vst3Folders;
  std::vector<std::filesystem::path> clapFolders;
  std::vector<std::filesystem::path> lv2Folders;
  std::vector<std::filesystem::path> ofxFolders;
  std::chrono::milliseconds timeout{15000};
};

// %CommonProgramFiles%\VST3 e a mesma pasta dos plugins de 32 bits
// (%CommonProgramFiles(x86)%\VST3).
std::vector<std::filesystem::path> defaultVst3Folders();

// Pacotes .vst3 (pastas com Contents) e arquivos .vst3 soltos.
std::vector<std::filesystem::path> findVst3Modules(
    const std::vector<std::filesystem::path>& folders);

// O binário que identifica o módulo na chave do cache (o de 64 bits do
// pacote; o de 32 bits se for o único).
std::filesystem::path vst3Binary(const std::filesystem::path& module);

// %CommonProgramFiles%\CLAP, %CommonProgramFiles(x86)%\CLAP e
// %LOCALAPPDATA%\Programs\Common\CLAP.
std::vector<std::filesystem::path> defaultClapFolders();

// Arquivos .clap (no Windows, a própria DLL).
std::vector<std::filesystem::path> findClapModules(
    const std::vector<std::filesystem::path>& folders);

// %CommonProgramFiles%\LV2 e %APPDATA%\LV2, o LV2_PATH padrão do Windows. Só
// 64 bits: a ponte de 32 bits não leva LV2 (D-108).
std::vector<std::filesystem::path> defaultLv2Folders();

// Pacotes .lv2 (pastas com manifest.ttl) direto dentro de cada pasta.
std::vector<std::filesystem::path> findLv2Bundles(
    const std::vector<std::filesystem::path>& folders);

// Chave de um pacote LV2 no cache: a soma dos tamanhos e a data mais nova
// dos arquivos do pacote (Turtle e DLLs), sem descer em subpastas.
platform::FileStamp lv2BundleStamp(const std::filesystem::path& bundle);

// %CommonProgramFiles%\OFX\Plugins e as pastas do OFX_PLUGIN_PATH.
std::vector<std::filesystem::path> defaultOfxFolders();

struct ScanResult {
  ModuleStatus status = ModuleStatus::Ok;
  std::string reason;
  std::vector<plugins::PluginDescription> plugins;
  std::vector<ofx::PluginInfo> effects;  // OFX
};

// Roda naar-scan.exe para um módulo e espera até timeout.
ScanResult scanOutOfProcess(const std::filesystem::path& scanExe,
                            const std::filesystem::path& module, std::chrono::milliseconds timeout,
                            plugins::PluginFormat format = plugins::PluginFormat::Vst3);

class Scanner {
 public:
  explicit Scanner(ScanConfig config);
  ~Scanner();
  Scanner(const Scanner&) = delete;
  Scanner& operator=(const Scanner&) = delete;

  // Lê o cache do disco. Rápido; não varre nada.
  bool loadCache();

  // Confere as pastas numa thread de fundo. rescanAll: varre tudo de novo,
  // inclusive a lista de bloqueio. onChange é chamado na thread de fundo
  // sempre que o cache muda e ao terminar.
  void startBackground(bool rescanAll, std::function<void()> onChange);
  // O mesmo, na thread atual.
  void scanNow(bool rescanAll);
  void cancel();
  bool scanning() const { return scanning_.load(); }

  PluginCache snapshot() const;
  // Tira um módulo do cache (e da lista de bloqueio): a próxima varredura o
  // lê de novo.
  void forget(const std::string& path);
  std::uint64_t version() const { return version_.load(); }

  // Progresso para a interface.
  std::uint32_t progressDone() const { return done_.load(); }
  std::uint32_t progressTotal() const { return total_.load(); }
  std::string currentModule() const;
  // Processos naar-scan.exe abertos desde a criação do Scanner.
  std::uint32_t processesSpawned() const { return spawned_.load(); }

  const ScanConfig& config() const { return config_; }

 private:
  void run(bool rescanAll);
  void notify();

  ScanConfig config_;
  mutable std::mutex mutex_;  // protege cache_ e current_
  PluginCache cache_;
  std::string current_;
  std::atomic<std::uint64_t> version_{0};
  std::atomic<bool> scanning_{false};
  std::atomic<bool> cancel_{false};
  std::atomic<std::uint32_t> done_{0};
  std::atomic<std::uint32_t> total_{0};
  std::atomic<std::uint32_t> spawned_{0};
  std::function<void()> onChange_;
  std::thread thread_;
};

}  // namespace naar::scanner
