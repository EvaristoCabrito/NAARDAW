#include "render/timeline.h"

namespace naar::render {

namespace {

std::uint64_t mix(std::uint64_t h, std::uint64_t v) {
  return (h ^ v) * 1099511628211ull;
}

std::uint64_t hashText(std::uint64_t h, const std::string& s) {
  for (const char ch : s) {
    h = mix(h, static_cast<std::uint8_t>(ch));
  }
  return h;
}

video::Blend blendOf(model::BlendMode m) {
  switch (m) {
    case model::BlendMode::Add:
      return video::Blend::Add;
    case model::BlendMode::Multiply:
      return video::Blend::Multiply;
    case model::BlendMode::Screen:
      return video::Blend::Screen;
    case model::BlendMode::Normal:
      break;
  }
  return video::Blend::Normal;
}

bool plays(const model::AutomationLane& l) {
  return l.mode != model::AutomationMode::Off && !l.points.empty();
}

}  // namespace

video::EffectRef effectRef(const model::OfxSlot& slot, const model::Clip& clip) {
  video::EffectRef e;
  e.slot = slot.id;
  e.pluginId = slot.pluginId;
  e.versionMajor = slot.versionMajor;
  e.path = slot.path;
  for (const model::OfxParamValue& p : slot.params) {
    e.params.push_back({p.name, p.numbers, p.text});
  }
  for (const model::AutomationLane& l : clip.video.automation) {
    if (l.target.kind == model::AutomationTargetKind::OfxParam && l.target.slot == slot.id &&
        plays(l)) {
      e.curves.push_back({l.target.name, static_cast<int>(l.target.param), l.points});
    }
  }
  return e;
}

video::VideoTimeline videoTimeline(const model::Project& project,
                                   const std::function<bool(model::Id)>& online, bool proxies) {
  video::VideoTimeline tl;
  tl.frameRate = project.settings.frameRate;
  tl.width = project.settings.width;
  tl.height = project.settings.height;
  for (const model::Track& t : project.tracks) {
    if (t.kind != model::TrackKind::Video || t.mute) {
      continue;  // trilha de vídeo muda não aparece
    }
    std::vector<video::VideoTimeline::Clip>& clips = tl.tracks.emplace_back();
    for (const model::Clip& c : t.clips) {
      video::VideoTimeline::Clip v;
      if (c.kind == model::ClipKind::Generator) {
        const model::OfxSlot& g = c.video.generator;
        if (g.bypass || g.pluginId.empty()) {
          continue;  // gerador desligado: nada
        }
        v.generator = true;
        v.generatorEffect = effectRef(g, c);
        v.frameRate = project.settings.frameRate;
        v.width = project.settings.width;
        v.height = project.settings.height;
        v.source = mix(0x6A09E667F3BCC908ull, g.id);
      } else if (c.kind == model::ClipKind::Video) {
        const model::Media* m = project.findMedia(c.media);
        const model::MediaStream* st = m != nullptr ? m->clipStream(c) : nullptr;
        if (st == nullptr || !online(c.media) || st->frameRate.num <= 0) {
          continue;
        }
        const bool proxy = proxies && !m->proxyPath.empty();
        v.path = proxy ? m->proxyPath : m->path;
        v.fileStream = proxy ? 0 : st->index;  // o proxy tem o vídeo no fluxo 0
        v.frameRate = st->frameRate;
        v.width = st->width;
        v.height = st->height;
        // Mesma mídia (pelo conteúdo) e fluxo: mesmos quadros no cache.
        std::uint64_t h = hashText(m->quickHash ^ 0x9E3779B97F4A7C15ull, v.path);
        v.source = h ^ (static_cast<std::uint64_t>(v.fileStream) << 56);
      } else {
        continue;
      }
      v.id = c.id;
      v.start = c.start;
      v.length = c.length;
      v.sourceOffset = c.sourceOffset;
      const model::VideoProps& p = c.video;
      v.layout.opacity = p.opacity;
      v.layout.x = p.x;
      v.layout.y = p.y;
      v.layout.scale = p.scale;
      v.layout.rotation = p.rotation;
      v.layout.cropLeft = p.cropLeft;
      v.layout.cropTop = p.cropTop;
      v.layout.cropRight = p.cropRight;
      v.layout.cropBottom = p.cropBottom;
      v.layout.blend = blendOf(p.blend);
      for (const model::AutomationLane& l : p.automation) {
        if (l.target.kind == model::AutomationTargetKind::Opacity && plays(l)) {
          v.opacityCurve = l.points;
        }
      }
      v.fadeIn = c.fadeIn.length;
      v.fadeOut = c.fadeOut.length;
      v.fadeInCurve = c.fadeIn.curve;
      v.fadeOutCurve = c.fadeOut.curve;
      for (const model::OfxSlot& s : p.effects) {
        if (!s.bypass && !s.pluginId.empty()) {
          v.effects.push_back(effectRef(s, c));
        }
      }
      switch (p.transition.kind) {
        case model::TransitionKind::Dissolve:
          v.transition = video::Transition::Dissolve;
          break;
        case model::TransitionKind::FadeToBlack:
          v.transition = video::Transition::FadeToBlack;
          break;
        case model::TransitionKind::Ofx:
          // Transição OFX desligada: corte.
          if (!p.transition.plugin.bypass && !p.transition.plugin.pluginId.empty()) {
            v.transition = video::Transition::Ofx;
            v.transitionEffect = effectRef(p.transition.plugin, c);
          }
          break;
        case model::TransitionKind::Cut:
          break;
      }
      clips.push_back(std::move(v));
    }
  }
  return tl;
}

}  // namespace naar::render
