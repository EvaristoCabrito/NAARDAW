#pragma once

// Janela própria do editor de um plugin (seção 6): janela de topo com a
// principal como dona; o editor ocupa toda a área cliente.
// Só na thread da interface.

#include <windows.h>

#include <functional>
#include <string>

#include "plugins/plugin_instance.h"

namespace naar::ui {

class PluginEditorWindow {
 public:
  PluginEditorWindow() = default;
  ~PluginEditorWindow() { close(); }
  PluginEditorWindow(const PluginEditorWindow&) = delete;
  PluginEditorWindow& operator=(const PluginEditorWindow&) = delete;

  // onClosed: chamado quando o usuário fecha a janela.
  bool open(HWND owner, plugins::IPluginInstance* plugin, const std::string& title,
            std::function<void()> onClosed);
  void close();
  bool isOpen() const { return hwnd_ != nullptr; }
  HWND hwnd() const { return hwnd_; }

  // O plugin pediu outro tamanho (IPlugFrame::resizeView): muda a área
  // cliente agora, antes de o host avisar o editor.
  void resizeToEditor(plugins::EditorSize size);

 private:
  static LRESULT CALLBACK wndProcThunk(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
  LRESULT wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
  DWORD style() const;
  void setClientSize(int width, int height);

  HWND hwnd_ = nullptr;
  plugins::IPluginInstance* plugin_ = nullptr;
  std::function<void()> onClosed_;
  bool resizable_ = false;
  bool settingSize_ = false;
};

}  // namespace naar::ui
