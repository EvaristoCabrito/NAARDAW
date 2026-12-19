#pragma once

// Clips de vídeo do projeto no formato do player e da exportação.

#include <functional>

#include "model/project.h"
#include "video/video_player.h"

namespace naar::render {

// Trilhas de vídeo visíveis (não mudas), de cima para baixo, só com os clips
// de mídia online (online(media)).
video::VideoTimeline videoTimeline(const model::Project& project,
                                   const std::function<bool(model::Id)>& online);

}  // namespace naar::render
