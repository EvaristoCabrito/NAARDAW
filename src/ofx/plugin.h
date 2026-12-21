#pragma once

// Binários .ofx e os plugins dentro deles (seção 8). Um binário é carregado
// uma vez por processo e fica aberto enquanto alguém usa um plugin dele; ao
// fechar, o host manda kOfxActionUnload aos plugins carregados e libera a DLL.

#include <ofxCore.h>

#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "ofx/objects.h"

namespace naar::ofx {

class Binary;

class Plugin {
 public:
  Plugin(Binary* binary, OfxPlugin* api);
  ~Plugin();
  Plugin(const Plugin&) = delete;
  Plugin& operator=(const Plugin&) = delete;

  const std::string& id() const { return id_; }
  int versionMajor() const { return major_; }
  int versionMinor() const { return minor_; }
  Binary* binary() const { return binary_; }
  bool imageEffect() const { return imageEffect_; }

  // Chama a ação. As ações fora da renderização passam uma por vez.
  OfxStatus action(const char* name, const void* handle, PropertySet* in, PropertySet* out);
  // Load e Describe, uma vez; false com *error se o plugin recusou.
  bool describe(std::string* error);
  Effect* descriptor() { return descriptor_.get(); }
  // DescribeInContext, uma vez por contexto (kOfxImageEffectContext*).
  Effect* contextDescriptor(const std::string& context, std::string* error);
  bool supports(const std::string& context) const;

  // Segurança de renderização declarada pelo plugin.
  bool renderUnsafe() const;
  bool renderFullySafe() const;
  bool hostFrameThreading() const;
  // Ações (e renderização de plugins "unsafe") passam por aqui.
  std::recursive_mutex& mutex() { return mutex_; }

  void unload();

 private:
  Binary* binary_;
  OfxPlugin* api_;
  std::string id_;
  int major_ = 0;
  int minor_ = 0;
  bool imageEffect_ = false;
  bool loaded_ = false;
  bool failed_ = false;
  std::string failure_;
  std::unique_ptr<Effect> descriptor_;
  std::map<std::string, std::unique_ptr<Effect>> contexts_;
  std::recursive_mutex mutex_;
};

class Binary {
 public:
  // Abre (ou reaproveita) o binário; nullptr e *error se não carregou.
  static std::shared_ptr<Binary> open(const std::filesystem::path& path, std::string* error);
  ~Binary();
  Binary(const Binary&) = delete;
  Binary& operator=(const Binary&) = delete;

  const std::filesystem::path& path() const { return path_; }
  // Pasta *.ofx.bundle que contém o binário (vazia se não está num bundle).
  std::filesystem::path bundle() const;
  const std::vector<std::unique_ptr<Plugin>>& plugins() const { return plugins_; }
  // O plugin com este id e versão maior (a maior versão menor, se houver várias).
  Plugin* find(const std::string& id, int versionMajor) const;

 private:
  Binary() = default;

  std::filesystem::path path_;
  void* module_ = nullptr;
  std::vector<std::unique_ptr<Plugin>> plugins_;
};

// O OfxHost que todo plugin recebe no setHost.
OfxHost* hostStruct();

}  // namespace naar::ofx
