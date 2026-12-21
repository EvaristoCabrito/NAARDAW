#pragma once

// Navegador à esquerda (seção 10): arquivos do disco, mídia do projeto e
// lista de plugins com busca. Tudo pode ser arrastado para a timeline.

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include "plugins/plugin_instance.h"
#include "scanner/scanner.h"
#include "ui/editor_state.h"
#include "ui/session.h"

namespace naar::ui {

class BrowserView {
 public:
  void draw(Session& s, EditorState& e, scanner::Scanner* scanner, bool* open);

  // Lista atual de plugins (ordenada por nome); o índice vai no arrasto.
  const std::vector<plugins::PluginDescription>& plugins() const { return plugins_; }
  const plugins::PluginDescription* plugin(int index) const {
    return index >= 0 && index < static_cast<int>(plugins_.size())
               ? &plugins_[static_cast<std::size_t>(index)]
               : nullptr;
  }
  // Plugins OFX da varredura (etapa 8), ordenados por nome.
  const std::vector<ofx::PluginInfo>& effects() const { return effects_; }
  // Atualiza a lista se a varredura mudou. true se mudou.
  bool refreshPlugins(scanner::Scanner* scanner);

  void setFolder(const std::filesystem::path& folder);
  const std::filesystem::path& folder() const { return folder_; }

  std::function<void(const std::filesystem::path&)> onImportFile;
  std::function<void(const plugins::PluginDescription&)> onInsertPlugin;
  std::function<void(model::Id media)> onRelink;
  std::function<void()> wake;

 private:
  struct Entry {
    std::filesystem::path path;
    std::string name;
    bool directory = false;
    std::uint64_t size = 0;
  };
  void filesTab(Session& s, EditorState& e);
  void mediaTab(Session& s, EditorState& e);
  void pluginsTab(scanner::Scanner* scanner);
  void listFolder();
  void filterPlugins();

  std::filesystem::path folder_;
  std::vector<Entry> entries_;
  std::vector<std::filesystem::path> drives_;
  bool listed_ = false;
  std::string folderError_;

  std::uint64_t listVersion_ = ~0ull;
  std::vector<plugins::PluginDescription> plugins_;
  std::vector<ofx::PluginInfo> effects_;
  std::vector<scanner::ModuleEntry> problems_;
  std::vector<int> filtered_;
  std::array<char, 128> search_{};
  std::string lastSearch_ = "\x01";
};

}  // namespace naar::ui
