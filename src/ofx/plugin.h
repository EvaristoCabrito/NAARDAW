#pragma once

// Binários .ofx e os plugins dentro deles (seção 8). Um binário é carregado
// uma vez por processo e fica aberto enquanto alguém usa um plugin dele; ao
// fechar, o host manda kOfxActionUnload aos plugins carregados e libera a DLL.

#include <ofxCore.h>

#include <condition_variable>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "ofx/objects.h"

namespace naar::ofx {

class Binary;

// O módulo de um binário, comum a todas as aberturas dele no processo. Os
// plugins de um binário dividem as globais dele (a biblioteca de apoio do
// OpenFX guarda ali as suítes do host e a contagem de Loads), então as ações
// fora da renderização passam uma por vez no módulo inteiro, e uma abertura
// nova espera a anterior descarregar (D-115).
struct Module {
  std::recursive_mutex mutex;
  std::condition_variable_any unloaded;
  bool loaded = false;           // com a trava
  std::weak_ptr<Binary> binary;  // com a trava
};

class Plugin {
 public:
  // Trava das ações fora da renderização: a do plugin (que também segura a
  // renderização dos "unsafe") e, sempre depois dela, a do módulo.
  class ActionLock {
   public:
    explicit ActionLock(Plugin& plugin);
    ActionLock(const ActionLock&) = delete;
    ActionLock& operator=(const ActionLock&) = delete;

   private:
    std::lock_guard<std::recursive_mutex> plugin_;
    std::lock_guard<std::recursive_mutex> module_;
  };

  Plugin(Binary* binary, OfxPlugin* api);
  ~Plugin();
  Plugin(const Plugin&) = delete;
  Plugin& operator=(const Plugin&) = delete;

  const std::string& id() const { return id_; }
  int versionMajor() const { return major_; }
  int versionMinor() const { return minor_; }
  Binary* binary() const { return binary_; }
  bool imageEffect() const { return imageEffect_; }

  // Chama a ação. Fora da renderização, com um ActionLock.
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
  // A renderização dos plugins "unsafe" passa por aqui.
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
  Module& module() const { return *module_; }
  // Pasta *.ofx.bundle que contém o binário (vazia se não está num bundle).
  std::filesystem::path bundle() const;
  const std::vector<std::unique_ptr<Plugin>>& plugins() const { return plugins_; }
  // O plugin com este id e versão maior (a maior versão menor, se houver várias).
  Plugin* find(const std::string& id, int versionMajor) const;

 private:
  Binary() = default;

  std::filesystem::path path_;
  std::shared_ptr<Module> module_;
  void* library_ = nullptr;
  std::vector<std::unique_ptr<Plugin>> plugins_;
};

// O OfxHost que todo plugin recebe no setHost.
OfxHost* hostStruct();

}  // namespace naar::ofx
