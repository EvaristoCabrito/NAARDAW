#pragma once

// Clips de vídeo do projeto no formato do player e da exportação.

#include <functional>

#include "model/project.h"
#include "video/video_timeline.h"

namespace naar::render {

// Trilhas de vídeo visíveis (não mudas), de cima para baixo, só com os clips
// de mídia online (online(media)) e os geradores. proxies: os clips de mídia
// com proxy (Media::proxyPath) leem o proxy (o preview, com o botão de
// proxies ligado; a exportação sempre usa o original).
video::VideoTimeline videoTimeline(const model::Project& project,
                                   const std::function<bool(model::Id)>& online,
                                   bool proxies = false);

// O efeito OFX como o vídeo e o host OFX o recebem (as curvas das faixas
// ligadas do clip que apontam para o slot).
video::EffectRef effectRef(const model::OfxSlot& slot, const model::Clip& clip);

}  // namespace naar::render
