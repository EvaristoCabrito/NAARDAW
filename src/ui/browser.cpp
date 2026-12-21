#include "ui/browser.h"

#include <imgui.h>
#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cwctype>
#include <format>

#include "platform/win/paths.h"
#include "ui/edit_actions.h"

namespace naar::ui {

namespace fs = std::filesystem;
using plugins::PluginDescription;

namespace {

std::string lower(std::string_view s) {
  std::string out(s);
  std::transform(out.begin(), out.end(), out.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return out;
}

std::wstring lowerW(std::wstring s) {
  std::transform(s.begin(), s.end(), s.begin(),
                 [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
  return s;
}

std::string sizeText(std::uint64_t bytes) {
  if (bytes >= 1024ull * 1024 * 1024) {
    return std::format("{:.1f} GB", static_cast<double>(bytes) / (1024.0 * 1024 * 1024));
  }
  if (bytes >= 1024ull * 1024) {
    return std::format("{:.1f} MB", static_cast<double>(bytes) / (1024.0 * 1024));
  }
  return std::format("{} KB", (bytes + 1023) / 1024);
}

void fileDragSource(const fs::path& path, const std::string& name) {
  if (ImGui::BeginDragDropSource()) {
    const std::string utf8 = platform::toUtf8(path.wstring());
    ImGui::SetDragDropPayload(kDragFile, utf8.data(), utf8.size());
    ImGui::TextUnformatted(name.c_str());
    ImGui::EndDragDropSource();
  }
}

}  // namespace

void BrowserView::setFolder(const fs::path& folder) {
  folder_ = folder;
  listed_ = false;
}

void BrowserView::draw(Session& s, EditorState& e, scanner::Scanner* scanner, bool* open) {
  if (!ImGui::Begin("Navegador", open)) {
    ImGui::End();
    return;
  }
  if (ImGui::BeginTabBar("abas")) {
    if (ImGui::BeginTabItem("Arquivos")) {
      filesTab(s, e);
      ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem("Mídia")) {
      mediaTab(s, e);
      ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem("Plugins")) {
      pluginsTab(scanner);
      ImGui::EndTabItem();
    }
    ImGui::EndTabBar();
  }
  ImGui::End();
}

// --- Arquivos --------------------------------------------------------------------

void BrowserView::listFolder() {
  listed_ = true;
  entries_.clear();
  folderError_.clear();
  if (drives_.empty()) {
    const DWORD mask = GetLogicalDrives();
    for (int i = 0; i < 26; ++i) {
      if ((mask & (1u << i)) != 0) {
        drives_.emplace_back(std::wstring(1, static_cast<wchar_t>(L'A' + i)) + L":\\");
      }
    }
  }
  if (folder_.empty()) {
    return;
  }
  std::error_code ec;
  fs::directory_iterator it(folder_, fs::directory_options::skip_permission_denied, ec);
  if (ec) {
    folderError_ = "Não foi possível ler a pasta";
    return;
  }
  for (; it != fs::directory_iterator(); it.increment(ec)) {
    if (ec) {
      break;
    }
    const fs::directory_entry& d = *it;
    const DWORD attrs = GetFileAttributesW(d.path().c_str());
    if (attrs != INVALID_FILE_ATTRIBUTES &&
        (attrs & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) != 0) {
      continue;
    }
    Entry entry;
    entry.path = d.path();
    entry.name = platform::toUtf8(d.path().filename().wstring());
    std::error_code e2;
    entry.directory = d.is_directory(e2);
    if (!entry.directory) {
      if (!actions::isImportable(d.path())) {
        continue;
      }
      entry.size = d.file_size(e2);
    }
    entries_.push_back(std::move(entry));
  }
  std::sort(entries_.begin(), entries_.end(), [](const Entry& a, const Entry& b) {
    if (a.directory != b.directory) {
      return a.directory;
    }
    return lowerW(a.path.filename().wstring()) < lowerW(b.path.filename().wstring());
  });
}

void BrowserView::filesTab(Session& s, EditorState& e) {
  (void)s;
  (void)e;
  if (!listed_) {
    listFolder();
  }
  // Unidades e pasta de cima.
  ImGui::SetNextItemWidth(70.0f * ImGui::GetFontSize() / 16.0f);
  const std::string root =
      folder_.empty() ? std::string("--") : platform::toUtf8(folder_.root_path().wstring());
  if (ImGui::BeginCombo("##unidade", root.c_str())) {
    for (const fs::path& d : drives_) {
      if (ImGui::Selectable(platform::toUtf8(d.wstring()).c_str())) {
        setFolder(d);
      }
    }
    ImGui::EndCombo();
  }
  ImGui::SameLine();
  ImGui::BeginDisabled(folder_.empty() || folder_ == folder_.root_path());
  if (ImGui::Button("Acima")) {
    setFolder(folder_.parent_path());
  }
  ImGui::EndDisabled();
  ImGui::SameLine();
  if (ImGui::Button("Atualizar")) {
    listed_ = false;
  }
  ImGui::TextWrapped("%s", platform::toUtf8(folder_.wstring()).c_str());
  if (!folderError_.empty()) {
    ImGui::TextColored(ImVec4(0.95f, 0.45f, 0.4f, 1), "%s", folderError_.c_str());
  }
  ImGui::BeginChild("arquivos");
  fs::path next;
  ImGuiListClipper clipper;
  clipper.Begin(static_cast<int>(entries_.size()));
  while (clipper.Step()) {
    for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
      const Entry& en = entries_[static_cast<std::size_t>(i)];
      ImGui::PushID(i);
      if (en.directory) {
        if (ImGui::Selectable(("[" + en.name + "]").c_str(), false,
                              ImGuiSelectableFlags_AllowDoubleClick) &&
            ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
          next = en.path;
        }
      } else {
        if (ImGui::Selectable(en.name.c_str(), false, ImGuiSelectableFlags_AllowDoubleClick) &&
            ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && onImportFile) {
          onImportFile(en.path);
        }
        if (ImGui::IsItemHovered()) {
          ImGui::SetTooltip("%s\nDois cliques: importar no cursor. Ou arraste para a timeline.",
                            sizeText(en.size).c_str());
        }
        fileDragSource(en.path, en.name);
      }
      ImGui::PopID();
    }
  }
  ImGui::EndChild();
  if (!next.empty()) {
    setFolder(next);
  }
}

// --- Mídia do projeto ------------------------------------------------------------

void BrowserView::mediaTab(Session& s, EditorState& e) {
  (void)e;
  const model::Project& p = s.project();
  if (p.media.empty()) {
    ImGui::TextDisabled("Nenhuma mídia. Importe arrastando do Explorer.");
    return;
  }
  ImGui::BeginChild("midia");
  for (const model::Media& m : p.media) {
    ImGui::PushID(static_cast<int>(m.id));
    const fs::path path = platform::fromUtf8Path(m.path);
    const std::string name = platform::toUtf8(path.filename().wstring());
    const bool online = s.mediaOnline(m.id);
    if (!online) {
      ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(240, 120, 100, 255));
    }
    ImGui::Selectable(name.c_str());
    if (!online) {
      ImGui::PopStyleColor();
    }
    // Proxy (seção 7): pronto ou o progresso da geração.
    if (const auto st = s.proxyStatus(m.id)) {
      ImGui::SameLine();
      switch (st->state) {
        case video::ProxyMaker::State::Done:
          ImGui::TextDisabled("proxy");
          break;
        case video::ProxyMaker::State::Failed:
          ImGui::TextColored(ImVec4(0.95f, 0.45f, 0.4f, 1), "proxy falhou");
          if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s", st->error.c_str());
          }
          break;
        default:
          ImGui::TextDisabled("proxy %.0f %%", st->progress * 100.0);
          break;
      }
    } else if (!m.proxyPath.empty()) {
      ImGui::SameLine();
      ImGui::TextDisabled("proxy");
    }
    if (ImGui::IsItemHovered()) {
      ImGui::SetTooltip("%s\n%s%s", m.path.c_str(), formatTime(m.duration).c_str(),
                        online ? "" : "\nOffline: botão direito para localizar");
    }
    if (online && ImGui::BeginDragDropSource()) {
      ImGui::SetDragDropPayload(kDragMedia, &m.id, sizeof(m.id));
      ImGui::TextUnformatted(name.c_str());
      ImGui::EndDragDropSource();
    }
    if (ImGui::BeginPopupContextItem("m")) {
      if (ImGui::MenuItem("Localizar arquivo...") && onRelink) {
        onRelink(m.id);
      }
      if (ImGui::MenuItem("Gerar proxy", nullptr, false,
                          online && m.videoStream(0) != nullptr && m.proxyPath.empty())) {
        s.requestProxy(m.id);
      }
      ImGui::EndPopup();
    }
    ImGui::PopID();
  }
  ImGui::EndChild();
}

// --- Plugins ---------------------------------------------------------------------

bool BrowserView::refreshPlugins(scanner::Scanner* scanner) {
  if (scanner == nullptr || scanner->version() == listVersion_) {
    return false;
  }
  listVersion_ = scanner->version();
  const scanner::PluginCache cache = scanner->snapshot();
  plugins_.clear();
  effects_.clear();
  problems_.clear();
  for (const scanner::ModuleEntry& m : cache.modules) {
    if (m.status == scanner::ModuleStatus::Ok) {
      plugins_.insert(plugins_.end(), m.plugins.begin(), m.plugins.end());
      effects_.insert(effects_.end(), m.effects.begin(), m.effects.end());
    } else {
      problems_.push_back(m);
    }
  }
  std::sort(plugins_.begin(), plugins_.end(),
            [](const PluginDescription& a, const PluginDescription& b) {
              return lower(a.name) < lower(b.name);
            });
  std::sort(effects_.begin(), effects_.end(),
            [](const ofx::PluginInfo& a, const ofx::PluginInfo& b) {
              return lower(a.label) < lower(b.label);
            });
  lastSearch_ = "\x01";  // refazer o filtro
  return true;
}

void BrowserView::filterPlugins() {
  const std::string query = lower(search_.data());
  if (query == lastSearch_) {
    return;
  }
  lastSearch_ = query;
  filtered_.clear();
  for (std::size_t i = 0; i < plugins_.size(); ++i) {
    const PluginDescription& d = plugins_[i];
    if (query.empty() || lower(d.name).find(query) != std::string::npos ||
        lower(d.vendor).find(query) != std::string::npos ||
        lower(d.category).find(query) != std::string::npos) {
      filtered_.push_back(static_cast<int>(i));
    }
  }
}

void BrowserView::pluginsTab(scanner::Scanner* scanner) {
  refreshPlugins(scanner);
  filterPlugins();
  ImGui::SetNextItemWidth(-FLT_MIN);
  ImGui::InputTextWithHint("##busca", "Buscar por nome, fabricante ou categoria", search_.data(),
                           search_.size());
  if (scanner != nullptr) {
    if (scanner->scanning()) {
      ImGui::TextWrapped("Varrendo %u de %u: %s", scanner->progressDone(), scanner->progressTotal(),
                         scanner->currentModule().c_str());
    } else {
      ImGui::Text("%zu plugins (%zu mostrados)", plugins_.size(), filtered_.size());
      if (ImGui::SmallButton("Procurar novos")) {
        scanner->startBackground(false, wake);
      }
      ImGui::SameLine();
      if (ImGui::SmallButton("Varrer tudo de novo")) {
        scanner->startBackground(true, wake);
      }
    }
  }
  const float problemsHeight =
      problems_.empty() ? 0.0f : ImGui::GetTextLineHeightWithSpacing() * 6.0f;
  if (ImGui::BeginTable("lista", 3,
                        ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY |
                            ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV,
                        ImVec2(0.0f, -problemsHeight))) {
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("Nome", ImGuiTableColumnFlags_WidthStretch, 3.0f);
    ImGui::TableSetupColumn("Fabricante", ImGuiTableColumnFlags_WidthStretch, 2.0f);
    ImGui::TableSetupColumn("Tipo", ImGuiTableColumnFlags_WidthFixed);
    ImGui::TableHeadersRow();
    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(filtered_.size()));
    while (clipper.Step()) {
      for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
        const int index = filtered_[static_cast<std::size_t>(row)];
        const PluginDescription& d = plugins_[static_cast<std::size_t>(index)];
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::PushID(row);
        if (ImGui::Selectable(
                d.name.c_str(), false,
                ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowDoubleClick) &&
            ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && onInsertPlugin) {
          onInsertPlugin(d);
        }
        if (ImGui::IsItemHovered()) {
          ImGui::SetTooltip(
              "%s\n%s\nDois cliques: inserir na trilha selecionada.\n"
              "Ou arraste para uma trilha ou faixa do mixer.",
              d.category.c_str(), d.path.c_str());
        }
        if (ImGui::BeginDragDropSource()) {
          ImGui::SetDragDropPayload(kDragPlugin, &index, sizeof(index));
          ImGui::TextUnformatted(d.name.c_str());
          ImGui::EndDragDropSource();
        }
        ImGui::PopID();
        ImGui::TableSetColumnIndex(1);
        ImGui::TextUnformatted(d.vendor.c_str());
        ImGui::TableSetColumnIndex(2);
        // O mesmo plugin pode estar em VST3 e em CLAP.
        ImGui::Text("%s · %s", d.isInstrument ? "instr." : "efeito", plugins::formatName(d.format));
      }
    }
    ImGui::EndTable();
  }
  if (!problems_.empty()) {
    ImGui::SeparatorText("Lista de bloqueio e falhas");
    ImGui::BeginChild("problemas");
    for (std::size_t i = 0; i < problems_.size(); ++i) {
      const scanner::ModuleEntry& m = problems_[i];
      ImGui::PushID(static_cast<int>(i));
      if (ImGui::SmallButton("Tentar de novo") && scanner != nullptr) {
        scanner->forget(m.path);
        scanner->startBackground(false, wake);
      }
      ImGui::SameLine();
      ImGui::TextColored(
          m.status == scanner::ModuleStatus::Blocked ? ImVec4(0.95f, 0.45f, 0.35f, 1)
                                                     : ImVec4(0.85f, 0.75f, 0.4f, 1),
          "%s", platform::toUtf8(platform::fromUtf8Path(m.path).filename().wstring()).c_str());
      ImGui::SameLine();
      ImGui::TextDisabled("%s", m.reason.c_str());
      ImGui::PopID();
    }
    ImGui::EndChild();
  }
}

}  // namespace naar::ui
