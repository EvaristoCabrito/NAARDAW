#include "plugins/vst3/vst3_param_changes.h"

#include <bit>

namespace naar::plugins::vst3 {

using namespace Steinberg;
using namespace Steinberg::Vst;

tresult PLUGIN_API FixedParamValueQueue::getPoint(int32 index, int32& sampleOffset,
                                                  ParamValue& value) {
  if (index < 0 || index >= count_) {
    return kResultFalse;
  }
  sampleOffset = points_[static_cast<std::size_t>(index)].offset;
  value = points_[static_cast<std::size_t>(index)].value;
  return kResultTrue;
}

tresult PLUGIN_API FixedParamValueQueue::addPoint(int32 sampleOffset, ParamValue value,
                                                  int32& index) {
  // Posição de inserção (os pontos costumam chegar em ordem: procura do fim).
  int32 pos = count_;
  while (pos > 0 && points_[static_cast<std::size_t>(pos - 1)].offset > sampleOffset) {
    --pos;
  }
  if (pos > 0 && points_[static_cast<std::size_t>(pos - 1)].offset == sampleOffset) {
    points_[static_cast<std::size_t>(pos - 1)].value = value;
    index = pos - 1;
    return kResultTrue;
  }
  if (count_ == kMaxPoints) {
    points_[kMaxPoints - 1] = {sampleOffset, value};
    index = kMaxPoints - 1;
    return kResultTrue;
  }
  for (int32 i = count_; i > pos; --i) {
    points_[static_cast<std::size_t>(i)] = points_[static_cast<std::size_t>(i - 1)];
  }
  points_[static_cast<std::size_t>(pos)] = {sampleOffset, value};
  ++count_;
  index = pos;
  return kResultTrue;
}

tresult PLUGIN_API FixedParamValueQueue::queryInterface(const TUID queried, void** obj) {
  if (FUnknownPrivate::iidEqual(queried, IParamValueQueue::iid) ||
      FUnknownPrivate::iidEqual(queried, FUnknown::iid)) {
    *obj = static_cast<IParamValueQueue*>(this);
    return kResultOk;
  }
  *obj = nullptr;
  return kNoInterface;
}

void FixedParameterChanges::setCapacity(int queues) {
  queues = queues < 8 ? 8 : queues;
  queues_.assign(static_cast<std::size_t>(queues), FixedParamValueQueue{});
  const std::uint32_t tableSize = std::bit_ceil(static_cast<std::uint32_t>(queues) * 2u);
  table_.assign(tableSize, -1);
  usedSlots_.assign(static_cast<std::size_t>(queues), 0);
  mask_ = tableSize - 1;
  count_ = 0;
}

void FixedParameterChanges::clear() noexcept {
  for (int32 i = 0; i < count_; ++i) {
    table_[usedSlots_[static_cast<std::size_t>(i)]] = -1;
  }
  count_ = 0;
}

std::uint32_t FixedParameterChanges::slotFor(ParamID id) const noexcept {
  // Espalhamento multiplicativo de Fibonacci.
  std::uint32_t slot = (id * 2654435769u) & mask_;
  while (table_[slot] >= 0 &&
         queues_[static_cast<std::size_t>(table_[slot])].getParameterIdConst() != id) {
    slot = (slot + 1) & mask_;
  }
  return slot;
}

IParamValueQueue* PLUGIN_API FixedParameterChanges::getParameterData(int32 index) {
  if (index < 0 || index >= count_) {
    return nullptr;
  }
  return &queues_[static_cast<std::size_t>(index)];
}

IParamValueQueue* PLUGIN_API FixedParameterChanges::addParameterData(const ParamID& id,
                                                                     int32& index) {
  if (table_.empty()) {
    return nullptr;
  }
  const std::uint32_t slot = slotFor(id);
  if (table_[slot] >= 0) {
    index = table_[slot];
    return &queues_[static_cast<std::size_t>(index)];
  }
  if (count_ == static_cast<int32>(queues_.size())) {
    return nullptr;
  }
  index = count_;
  queues_[static_cast<std::size_t>(count_)].init(id);
  table_[slot] = count_;
  usedSlots_[static_cast<std::size_t>(count_)] = slot;
  ++count_;
  return &queues_[static_cast<std::size_t>(index)];
}

bool FixedParameterChanges::add(ParamID id, int32 offset, ParamValue value) noexcept {
  int32 index = 0;
  IParamValueQueue* queue = addParameterData(id, index);
  if (queue == nullptr) {
    return false;
  }
  int32 pointIndex = 0;
  return queue->addPoint(offset, value, pointIndex) == kResultTrue;
}

tresult PLUGIN_API FixedParameterChanges::queryInterface(const TUID queried, void** obj) {
  if (FUnknownPrivate::iidEqual(queried, IParameterChanges::iid) ||
      FUnknownPrivate::iidEqual(queried, FUnknown::iid)) {
    *obj = static_cast<IParameterChanges*>(this);
    return kResultOk;
  }
  *obj = nullptr;
  return kNoInterface;
}

}  // namespace naar::plugins::vst3
