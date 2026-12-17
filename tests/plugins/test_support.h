#pragma once

// Apoio aos testes com os plugins de teste do repositório (VST3 e CLAP).

#include <atomic>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "plugins/plugin_instance.h"

namespace naartest {

// Pasta com os pacotes .vst3 de teste desta configuração (Debug/Release).
std::filesystem::path pluginDir();
std::filesystem::path pluginBundle(const char* name);
std::filesystem::path scanExe();

// Lê a fábrica e cria a primeira classe de áudio do pacote.
std::unique_ptr<naar::plugins::IPluginInstance> loadTestPlugin(const char* name);

// Os mesmos plugins em CLAP.
std::filesystem::path clapPluginDir();
std::filesystem::path clapPluginFile(const char* name);
naar::plugins::PluginDescription testClapDescription(const char* name);
std::unique_ptr<naar::plugins::IPluginInstance> loadTestClap(const char* name);

// Violações do verificador da thread de áudio desde o início dos testes.
std::uint64_t realtimeViolations();

// Pasta temporária única, apagada no destrutor.
class TempDir {
 public:
  explicit TempDir(const char* tag);
  ~TempDir();
  TempDir(const TempDir&) = delete;
  TempDir& operator=(const TempDir&) = delete;
  const std::filesystem::path& path() const { return path_; }

 private:
  std::filesystem::path path_;
};

// Buffers planares estéreo para um bloco.
struct StereoBuffers {
  explicit StereoBuffers(int frames)
      : left(static_cast<std::size_t>(frames), 0.0f),
        right(static_cast<std::size_t>(frames), 0.0f) {
    ptrs[0] = left.data();
    ptrs[1] = right.data();
  }
  std::vector<float> left;
  std::vector<float> right;
  float* ptrs[2];
};

}  // namespace naartest
