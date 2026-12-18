#pragma once

// Interface comum de um plugin carregado (seção 6). Todos os formatos ficam
// atrás dela.
//
// Threads:
// - process() roda só na thread de áudio, sem alocar nem travar.
// - Todo o resto roda só na thread da interface.
// - setParam() vale para a interface e para o processador: o valor vai ao
//   processador por uma fila sem lock e entra no próximo bloco.

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "plugins/plugin_types.h"

namespace naar::plugins {

// Códigos de queda do NAAR, fora da faixa das exceções do Windows (0xC...).
inline constexpr std::uint32_t kCrashHung = 0x4E410001;         // isolado: parou de responder
inline constexpr std::uint32_t kCrashProcessLost = 0x4E410002;  // isolado: o processo fechou

// Notificações do plugin para o host. Chamadas na thread da interface.
class IPluginListener {
 public:
  virtual ~IPluginListener() = default;
  virtual void latencyChanged() = 0;
  virtual void parametersChanged() = 0;
  virtual void busesChanged() = 0;
  // O plugin pediu para ser recarregado/reprocessado (VST3 kReloadComponent).
  virtual void restartRequested() = 0;
  // O editor pediu um novo tamanho (pixels físicos).
  virtual void editorResizeRequested(EditorSize size) = 0;
};

class IPluginInstance {
 public:
  virtual ~IPluginInstance() = default;

  virtual const PluginDescription& description() const = 0;
  virtual void setListener(IPluginListener* listener) = 0;

  // --- Ciclo de vida ---
  virtual bool prepare(double sampleRate, int maxBlock, ProcessMode mode) = 0;
  virtual void release() = 0;
  virtual void reset() = 0;
  virtual bool isPrepared() const = 0;

  // --- Áudio (thread de áudio) ---
  virtual void process(ProcessBlock& block) noexcept = 0;

  // --- Barramentos ---
  virtual BusLayout busLayout() const = 0;
  virtual bool setBusLayout(const BusLayout& layout) = 0;

  // --- Parâmetros ---
  virtual std::uint32_t paramCount() const = 0;
  virtual ParamInfo paramInfo(std::uint32_t index) const = 0;
  virtual double paramValue(std::uint32_t id) const = 0;
  virtual std::string paramText(std::uint32_t id, double value) const = 0;
  virtual void setParam(std::uint32_t id, double value) = 0;
  // Último parâmetro mexido pelo editor do plugin (VST3 performEdit) ou por
  // setParam(), para "aprender" um controlador MIDI: (contagem << 32) | id;
  // 0 = nenhum ainda. Qualquer thread.
  virtual std::uint64_t lastEdit() const = 0;
  // O plugin pediu para ser processado (CLAP request_process/request_flush,
  // por exemplo uma edição no editor): o motor acorda a trilha que dormia em
  // silêncio. Qualquer thread; devolve o pedido e o zera.
  virtual bool takeProcessRequest() noexcept { return false; }

  // Aplica na interface o que veio do processador (parâmetros de saída) e
  // atende pedidos pendentes do plugin. Chamar periodicamente na thread da
  // interface. Devolve true se algo mudou.
  virtual bool idle() = 0;

  // --- Estado ---
  virtual std::vector<std::uint8_t> saveState() = 0;
  virtual bool loadState(std::span<const std::uint8_t> state) = 0;

  // --- Latência e cauda ---
  virtual std::uint32_t latencySamples() const = 0;
  virtual std::uint32_t tailSamples() const = 0;

  // --- Editor ---
  virtual bool hasEditor() const = 0;
  // parentWindow: HWND no Windows. O editor ocupa toda a área do pai.
  virtual bool openEditor(void* parentWindow, float contentScale) = 0;
  // true: o editor abre numa janela própria (plugin isolado, em outro
  // processo); openEditor() recebe a janela dona e editorOpen() passa a
  // falso quando o usuário fecha essa janela (visto em idle()).
  virtual bool editorInOwnWindow() const { return false; }
  virtual void closeEditor() = 0;
  virtual bool editorOpen() const = 0;
  virtual EditorSize editorSize() const = 0;
  virtual bool editorResizable() const = 0;
  // Ajusta um tamanho proposto pelo usuário aos limites do editor.
  virtual EditorSize constrainEditorSize(EditorSize proposed) = 0;
  // A janela do editor mudou de tamanho (pelo usuário ou após um pedido).
  virtual void setEditorSize(EditorSize size) = 0;
  virtual void setEditorScale(float contentScale) = 0;

  // --- Falha ---
  // Verdadeiro depois que uma chamada para dentro do plugin falhou (exceção
  // estruturada capturada). O plugin não é mais chamado; o slot fica mudo.
  virtual bool crashed() const = 0;
  virtual std::uint32_t crashCode() const = 0;
};

// Cria uma instância do formato certo para a descrição. Thread da interface.
// Devolve nullptr e preenche *error se o plugin não puder ser carregado.
std::unique_ptr<IPluginInstance> createPluginInstance(const PluginDescription& description,
                                                      std::string* error);

}  // namespace naar::plugins
