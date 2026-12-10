#pragma once

// IParameterChanges e IParamValueQueue de tamanho fixo para a thread de áudio.
// A classe do SDK (hosting/parameterchanges.h) cresce std::vector durante o
// processamento; esta reserva tudo em setCapacity() e nunca aloca depois.

#include <pluginterfaces/vst/ivstparameterchanges.h>

#include <array>
#include <cstdint>
#include <vector>

namespace naar::plugins::vst3 {

class FixedParamValueQueue final : public Steinberg::Vst::IParamValueQueue {
 public:
  static constexpr int kMaxPoints = 64;

  void init(Steinberg::Vst::ParamID id) noexcept {
    id_ = id;
    count_ = 0;
  }

  Steinberg::Vst::ParamID PLUGIN_API getParameterId() override { return id_; }
  Steinberg::Vst::ParamID getParameterIdConst() const noexcept { return id_; }
  Steinberg::int32 PLUGIN_API getPointCount() override { return count_; }
  Steinberg::tresult PLUGIN_API getPoint(Steinberg::int32 index, Steinberg::int32& sampleOffset,
                                         Steinberg::Vst::ParamValue& value) override;
  // Mantém os pontos em ordem de deslocamento. Mesmo deslocamento: substitui.
  // Fila cheia: o último ponto recebe o valor novo.
  Steinberg::tresult PLUGIN_API addPoint(Steinberg::int32 sampleOffset,
                                         Steinberg::Vst::ParamValue value,
                                         Steinberg::int32& index) override;

  Steinberg::tresult PLUGIN_API queryInterface(const Steinberg::TUID queried, void** obj) override;
  Steinberg::uint32 PLUGIN_API addRef() override { return 1; }
  Steinberg::uint32 PLUGIN_API release() override { return 1; }

 private:
  struct Point {
    Steinberg::int32 offset;
    Steinberg::Vst::ParamValue value;
  };
  Steinberg::Vst::ParamID id_ = 0;
  Steinberg::int32 count_ = 0;
  std::array<Point, kMaxPoints> points_{};
};

class FixedParameterChanges final : public Steinberg::Vst::IParameterChanges {
 public:
  // Fora da thread de áudio.
  void setCapacity(int queues);
  // Thread de áudio.
  void clear() noexcept;
  // Atalho para o host: acrescenta um ponto. Devolve false se não coube.
  bool add(Steinberg::Vst::ParamID id, Steinberg::int32 offset,
           Steinberg::Vst::ParamValue value) noexcept;

  Steinberg::int32 PLUGIN_API getParameterCount() override { return count_; }
  Steinberg::Vst::IParamValueQueue* PLUGIN_API getParameterData(Steinberg::int32 index) override;
  Steinberg::Vst::IParamValueQueue* PLUGIN_API addParameterData(const Steinberg::Vst::ParamID& id,
                                                                Steinberg::int32& index) override;

  Steinberg::tresult PLUGIN_API queryInterface(const Steinberg::TUID queried, void** obj) override;
  Steinberg::uint32 PLUGIN_API addRef() override { return 1; }
  Steinberg::uint32 PLUGIN_API release() override { return 1; }

 private:
  // Tabela de espalhamento id -> índice da fila (endereçamento aberto).
  std::uint32_t slotFor(Steinberg::Vst::ParamID id) const noexcept;

  std::vector<FixedParamValueQueue> queues_;
  std::vector<std::int32_t> table_;       // -1 = vazio
  std::vector<std::uint32_t> usedSlots_;  // para limpar só o que foi usado
  std::uint32_t mask_ = 0;
  Steinberg::int32 count_ = 0;
};

}  // namespace naar::plugins::vst3
