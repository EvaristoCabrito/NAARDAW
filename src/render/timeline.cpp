#include "render/timeline.h"

namespace naar::render {

video::VideoTimeline videoTimeline(const model::Project& project,
                                   const std::function<bool(model::Id)>& online) {
  video::VideoTimeline tl;
  tl.frameRate = project.settings.frameRate;
  for (const model::Track& t : project.tracks) {
    if (t.kind != model::TrackKind::Video || t.mute) {
      continue;  // trilha de vídeo muda não aparece
    }
    std::vector<video::VideoTimeline::Clip>& clips = tl.tracks.emplace_back();
    for (const model::Clip& c : t.clips) {
      const model::Media* m = project.findMedia(c.media);
      const model::MediaStream* st = m != nullptr ? m->clipStream(c) : nullptr;
      if (st == nullptr || !online(c.media) || st->frameRate.num <= 0) {
        continue;
      }
      video::VideoTimeline::Clip v;
      v.id = c.id;
      v.path = m->path;
      v.fileStream = st->index;
      v.frameRate = st->frameRate;
      v.start = c.start;
      v.length = c.length;
      v.sourceOffset = c.sourceOffset;
      // Mesma mídia (pelo conteúdo) e fluxo: mesmos quadros no cache.
      std::uint64_t h = m->quickHash ^ 0x9E3779B97F4A7C15ull;
      for (const char ch : m->path) {
        h = (h ^ static_cast<std::uint8_t>(ch)) * 1099511628211ull;
      }
      v.source = h ^ (static_cast<std::uint64_t>(st->index) << 56);
      clips.push_back(std::move(v));
    }
  }
  return tl;
}

}  // namespace naar::render
