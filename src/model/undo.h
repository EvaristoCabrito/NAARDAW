#pragma once

// Comandos com apply() e revert(), desfazer e refazer ilimitados (seção 4).
//
// Toda edição passa por uma Transaction: ela guarda o estado "antes" de cada
// trilha (ou das configurações, ou da lista de mídia) na primeira vez que a
// edição a toca, deixa a edição mexer no projeto e, em finish(), guarda o
// "depois". O comando resultante só troca estados inteiros: desfazer volta ao
// estado anterior exato, bit a bit.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "model/project.h"

namespace naar::model {

class Command {
 public:
  virtual ~Command() = default;
  virtual void apply(Project& project) = 0;
  virtual void revert(Project& project) = 0;
  virtual const std::string& name() const = 0;
};

class Transaction {
 public:
  Transaction(Project& project, std::string name);
  Transaction(const Transaction&) = delete;
  Transaction& operator=(const Transaction&) = delete;

  Project& project() noexcept { return project_; }
  const Project& project() const noexcept { return project_; }

  // Trilha (ou master) para editar. nullptr se não existir.
  Track* track(Id id);
  // Acrescenta uma trilha na posição `index` (fim se maior que o tamanho).
  Track& addTrack(Track track, std::size_t index);
  void removeTrack(Id id);
  void moveTrack(Id id, std::size_t newIndex);
  ProjectSettings& settings();
  std::vector<Media>& media();
  Id newId();

  bool empty() const noexcept;
  // O comando com antes/depois, ou nullptr se nada mudou de fato.
  std::unique_ptr<Command> finish();

 private:
  struct TrackState {
    Id id = kNoId;
    std::optional<Track> before;
  };
  void touchTrack(Id id);
  void touchOrder();

  Project& project_;
  std::string name_;
  std::vector<TrackState> tracks_;
  std::optional<std::vector<Id>> orderBefore_;
  std::optional<ProjectSettings> settingsBefore_;
  std::optional<std::vector<Media>> mediaBefore_;
  Id nextIdBefore_;
};

class UndoStack {
 public:
  // O comando já foi aplicado (veio de Transaction::finish()).
  void push(std::unique_ptr<Command> command);
  // Aplica e guarda.
  void execute(Project& project, std::unique_ptr<Command> command);

  bool canUndo() const noexcept { return !done_.empty(); }
  bool canRedo() const noexcept { return !undone_.empty(); }
  bool undo(Project& project);
  bool redo(Project& project);
  const std::string* undoName() const noexcept;
  const std::string* redoName() const noexcept;
  std::size_t undoCount() const noexcept { return done_.size(); }
  void clear();

  // Muda a cada push, desfazer e refazer.
  std::uint64_t revision() const noexcept { return revision_; }
  // Estado salvo: dirty() é falso enquanto a revisão do topo for a salva.
  void markSaved() noexcept { savedRevision_ = topRevision(); }
  bool dirty() const noexcept { return savedRevision_ != topRevision(); }

 private:
  std::uint64_t topRevision() const noexcept;

  struct Entry {
    std::unique_ptr<Command> command;
    std::uint64_t id = 0;
  };
  std::vector<Entry> done_;
  std::vector<Entry> undone_;
  std::uint64_t nextEntryId_ = 1;
  std::uint64_t revision_ = 0;
  std::uint64_t savedRevision_ = 0;
};

}  // namespace naar::model
