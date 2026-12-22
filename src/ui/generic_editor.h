#pragma once

// Editor genérico de parâmetros (seção 6): um controle por parâmetro, para
// plugins sem interface própria (LV2 sem ui:WindowsUI, ou qualquer plugin
// sem editor). Parâmetros só de leitura aparecem como texto.

#include "plugins/plugin_instance.h"

namespace naar::ui {

// Desenha os controles na janela ImGui atual. Botão direito num controle
// volta ao valor padrão. Devolve true se algum valor mudou.
bool genericEditor(plugins::IPluginInstance& plugin);

}  // namespace naar::ui
