#pragma once

// Compila o grafo de áudio a partir do modelo (thread da interface).

#include <cstdint>
#include <functional>
#include <memory>

#include "audio/graph.h"
#include "model/project.h"
#include "plugins/plugin_instance.h"

namespace naar::audio {

class DiskStreamer;

struct GraphBuildInput {
  const model::Project* project = nullptr;
  double sampleRate = 48000.0;
  std::uint32_t maxBlock = 512;
  // Instância viva de um slot, já preparada; nullptr se não houver.
  std::function<plugins::IPluginInstance*(model::Id slot)> plugin;
  // false: a mídia está offline e os clips dela ficam fora do grafo.
  std::function<bool(model::Id media)> mediaOnline;
  DiskStreamer* streamer = nullptr;  // nullptr: grafo sem clips
  model::Id keyboardTrack = model::kNoId;
  // Faixas sendo gravadas agora (Engine::holdLane): entram seguradas.
  std::function<bool(model::Id track, const model::AutomationTarget& target)> laneHeld;
};

std::unique_ptr<CompiledGraph> buildGraph(const GraphBuildInput& input);

// Latência total (amostras) do caminho mais lento até a saída.
std::uint32_t graphLatency(const CompiledGraph& graph);

}  // namespace naar::audio
