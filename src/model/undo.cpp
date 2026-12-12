#include "model/undo.h"

#include <algorithm>
#include <utility>

namespace naar::model {

namespace {

std::vector<Id> trackOrder(const Project& p) {
  std::vector<Id> order;
  order.reserve(p.tracks.size());
  for (const Track& t : p.tracks) {
    order.push_back(t.id);
  }
  return order;
}

void applyOrder(Project& p, const std::vector<Id>& order) {
  std::vector<Track> sorted;
  sorted.reserve(p.tracks.size());
  for (const Id id : order) {
    const int i = p.trackIndex(id);
    if (i >= 0) {
      sorted.push_back(std::move(p.tracks[static_cast<std::size_t>(i)]));
      p.tracks[static_cast<std::size_t>(i)].id = kNoId;  // já movida
    }
  }
  for (Track& t : p.tracks) {
    if (t.id != kNoId) {
      sorted.push_back(std::move(t));
    }
  }
  p.tracks = std::move(sorted);
}

class SnapshotCommand final : public Command {
 public:
  struct TrackChange {
    Id id = kNoId;
    std::optional<Track> before;
    std::optional<Track> after;
  };

  std::string name_;
  std::vector<TrackChange> tracks;
  std::optional<std::vector<Id>> orderBefore;
  std::optional<std::vector<Id>> orderAfter;
  std::optional<ProjectSettings> settingsBefore;
  std::optional<ProjectSettings> settingsAfter;
  std::optional<std::vector<Media>> mediaBefore;
  std::optional<std::vector<Media>> mediaAfter;
  Id nextIdBefore = 0;
  Id nextIdAfter = 0;

  void apply(Project& project) override { set(project, true); }
  void revert(Project& project) override { set(project, false); }
  const std::string& name() const override { return name_; }

 private:
  void set(Project& p, bool after) const {
    for (const TrackChange& c : tracks) {
      const std::optional<Track>& state = after ? c.after : c.before;
      if (c.id == p.master.id) {
        if (state) {
          p.master = *state;
        }
        continue;
      }
      const int index = p.trackIndex(c.id);
      if (state) {
        if (index >= 0) {
          p.tracks[static_cast<std::size_t>(index)] = *state;
        } else {
          p.tracks.push_back(*state);
        }
      } else if (index >= 0) {
        p.tracks.erase(p.tracks.begin() + index);
      }
    }
    if (const auto& order = after ? orderAfter : orderBefore) {
      applyOrder(p, *order);
    }
    if (const auto& s = after ? settingsAfter : settingsBefore) {
      p.settings = *s;
    }
    if (const auto& m = after ? mediaAfter : mediaBefore) {
      p.media = *m;
    }
    p.nextId = after ? nextIdAfter : nextIdBefore;
  }
};

}  // namespace

Transaction::Transaction(Project& project, std::string name)
    : project_(project), name_(std::move(name)), nextIdBefore_(project.nextId) {}

void Transaction::touchTrack(Id id) {
  for (const TrackState& s : tracks_) {
    if (s.id == id) {
      return;
    }
  }
  TrackState s;
  s.id = id;
  if (const Track* t = project_.findTrack(id)) {
    s.before = *t;
  }
  tracks_.push_back(std::move(s));
}

void Transaction::touchOrder() {
  if (!orderBefore_) {
    orderBefore_ = trackOrder(project_);
  }
}

Track* Transaction::track(Id id) {
  if (project_.findTrack(id) == nullptr) {
    return nullptr;
  }
  touchTrack(id);
  return project_.findTrack(id);
}

Track& Transaction::addTrack(Track track, std::size_t index) {
  touchOrder();
  touchTrack(track.id);
  index = std::min(index, project_.tracks.size());
  return *project_.tracks.insert(project_.tracks.begin() + static_cast<std::ptrdiff_t>(index),
                                 std::move(track));
}

void Transaction::removeTrack(Id id) {
  const int index = project_.trackIndex(id);
  if (index < 0) {
    return;
  }
  touchOrder();
  touchTrack(id);
  project_.tracks.erase(project_.tracks.begin() + index);
}

void Transaction::moveTrack(Id id, std::size_t newIndex) {
  const int index = project_.trackIndex(id);
  if (index < 0) {
    return;
  }
  touchOrder();
  Track t = std::move(project_.tracks[static_cast<std::size_t>(index)]);
  project_.tracks.erase(project_.tracks.begin() + index);
  newIndex = std::min(newIndex, project_.tracks.size());
  project_.tracks.insert(project_.tracks.begin() + static_cast<std::ptrdiff_t>(newIndex),
                         std::move(t));
}

ProjectSettings& Transaction::settings() {
  if (!settingsBefore_) {
    settingsBefore_ = project_.settings;
  }
  return project_.settings;
}

std::vector<Media>& Transaction::media() {
  if (!mediaBefore_) {
    mediaBefore_ = project_.media;
  }
  return project_.media;
}

Id Transaction::newId() {
  return project_.newId();
}

bool Transaction::empty() const noexcept {
  return tracks_.empty() && !orderBefore_ && !settingsBefore_ && !mediaBefore_ &&
         project_.nextId == nextIdBefore_;
}

std::unique_ptr<Command> Transaction::finish() {
  auto cmd = std::make_unique<SnapshotCommand>();
  cmd->name_ = name_;
  bool changed = false;
  for (TrackState& s : tracks_) {
    SnapshotCommand::TrackChange c;
    c.id = s.id;
    c.before = std::move(s.before);
    if (const Track* t = project_.findTrack(s.id)) {
      c.after = *t;
    }
    if (c.before != c.after) {
      changed = true;
      cmd->tracks.push_back(std::move(c));
    }
  }
  tracks_.clear();
  if (orderBefore_) {
    std::vector<Id> after = trackOrder(project_);
    if (after != *orderBefore_) {
      changed = true;
      cmd->orderBefore = std::move(orderBefore_);
      cmd->orderAfter = std::move(after);
    }
    orderBefore_.reset();
  }
  if (settingsBefore_) {
    if (*settingsBefore_ != project_.settings) {
      changed = true;
      cmd->settingsBefore = std::move(settingsBefore_);
      cmd->settingsAfter = project_.settings;
    }
    settingsBefore_.reset();
  }
  if (mediaBefore_) {
    if (*mediaBefore_ != project_.media) {
      changed = true;
      cmd->mediaBefore = std::move(mediaBefore_);
      cmd->mediaAfter = project_.media;
    }
    mediaBefore_.reset();
  }
  cmd->nextIdBefore = nextIdBefore_;
  cmd->nextIdAfter = project_.nextId;
  // Ids gastos sem outra mudança não justificam um passo de desfazer: o
  // projeto volta ao contador anterior.
  if (!changed) {
    project_.nextId = nextIdBefore_;
    return nullptr;
  }
  nextIdBefore_ = project_.nextId;
  return cmd;
}

// --- UndoStack ----------------------------------------------------------------

void UndoStack::push(std::unique_ptr<Command> command) {
  if (!command) {
    return;
  }
  done_.push_back(Entry{std::move(command), nextEntryId_++});
  undone_.clear();
  ++revision_;
}

void UndoStack::execute(Project& project, std::unique_ptr<Command> command) {
  if (!command) {
    return;
  }
  command->apply(project);
  push(std::move(command));
}

bool UndoStack::undo(Project& project) {
  if (done_.empty()) {
    return false;
  }
  Entry e = std::move(done_.back());
  done_.pop_back();
  e.command->revert(project);
  undone_.push_back(std::move(e));
  ++revision_;
  return true;
}

bool UndoStack::redo(Project& project) {
  if (undone_.empty()) {
    return false;
  }
  Entry e = std::move(undone_.back());
  undone_.pop_back();
  e.command->apply(project);
  done_.push_back(std::move(e));
  ++revision_;
  return true;
}

const std::string* UndoStack::undoName() const noexcept {
  return done_.empty() ? nullptr : &done_.back().command->name();
}

const std::string* UndoStack::redoName() const noexcept {
  return undone_.empty() ? nullptr : &undone_.back().command->name();
}

void UndoStack::clear() {
  done_.clear();
  undone_.clear();
  ++revision_;
  savedRevision_ = 0;
}

std::uint64_t UndoStack::topRevision() const noexcept {
  return done_.empty() ? 0 : done_.back().id;
}

}  // namespace naar::model
