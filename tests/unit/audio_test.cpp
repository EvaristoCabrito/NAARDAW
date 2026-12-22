// Testes da etapa 1 sem plugin nem dispositivo: conversão de amostras,
// sintetizador, teclado do computador e configurações.

#include <doctest/doctest.h>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <vector>

#include "platform/win/wasapi/sample_convert.h"
#include "ui/computer_keyboard.h"
#include "ui/settings.h"

using namespace naar;
using platform::wasapi::SampleFormat;

TEST_CASE("sample_convert: arredondamento, saturação e NaN") {
  using platform::wasapi::floatToInt;
  CHECK(floatToInt(0.0f, 16) == 0);
  CHECK(floatToInt(1.0f, 16) == 32767);  // satura em +1
  CHECK(floatToInt(-1.0f, 16) == -32768);
  CHECK(floatToInt(2.0f, 16) == 32767);
  CHECK(floatToInt(-2.0f, 16) == -32768);
  CHECK(floatToInt(0.5f, 16) == 16384);
  CHECK(floatToInt(1.0f, 24) == 8388607);
  CHECK(floatToInt(-1.0f, 24) == -8388608);
  CHECK(floatToInt(1.0f, 32) == 2147483647);
  CHECK(floatToInt(-1.0f, 32) == std::numeric_limits<std::int32_t>::min());
  CHECK(floatToInt(std::numeric_limits<float>::quiet_NaN(), 24) == 0);
}

TEST_CASE("sample_convert: intercala e completa canais com silêncio") {
  const float left[3] = {0.5f, -0.5f, 1.0f};
  const float right[3] = {0.25f, 0.0f, -1.0f};
  const float* planar[2] = {left, right};

  SUBCASE("float32, 2 -> 4 canais") {
    float out[12];
    std::memset(out, 0xFF, sizeof(out));
    platform::wasapi::interleave(planar, 2, 4, 3, SampleFormat::Float32, out);
    CHECK(out[0] == 0.5f);
    CHECK(out[1] == 0.25f);
    CHECK(out[2] == 0.0f);
    CHECK(out[3] == 0.0f);
    CHECK(out[4] == -0.5f);
    CHECK(out[9] == -1.0f);
  }
  SUBCASE("int16") {
    std::int16_t out[6];
    platform::wasapi::interleave(planar, 2, 2, 3, SampleFormat::Int16, out);
    CHECK(out[0] == 16384);
    CHECK(out[1] == 8192);
    CHECK(out[4] == 32767);
    CHECK(out[5] == -32768);
  }
  SUBCASE("int24 compactado (3 bytes, little endian)") {
    std::uint8_t out[18];
    platform::wasapi::interleave(planar, 2, 2, 3, SampleFormat::Int24, out);
    const auto read24 = [&](std::size_t i) {
      const std::size_t at = i * 3;
      std::int32_t v = out[at] | (out[at + 1] << 8) | (out[at + 2] << 16);
      return (v & 0x800000) != 0 ? v - 0x1000000 : v;
    };
    CHECK(read24(0) == 4194304);
    CHECK(read24(2) == -4194304);
    CHECK(read24(4) == 8388607);
    CHECK(read24(5) == -8388608);
  }
  SUBCASE("int24 em 32 bits: valor na parte alta") {
    std::int32_t out[6];
    platform::wasapi::interleave(planar, 2, 2, 3, SampleFormat::Int24In32, out);
    CHECK(out[0] == 4194304 * 256);
    CHECK((out[1] & 0xFF) == 0);
  }
  SUBCASE("int32") {
    std::int32_t out[6];
    platform::wasapi::interleave(planar, 2, 2, 3, SampleFormat::Int32, out);
    CHECK(out[0] == 1073741824);
    CHECK(out[4] == 2147483647);
  }
}

TEST_CASE("computer_keyboard: mapa de teclas, oitava e velocidade") {
  using namespace ui::keyboard;
  CHECK(noteForKey('A', kDefaultOctave) == 60);
  CHECK(noteForKey('W', kDefaultOctave) == 61);
  CHECK(noteForKey('J', kDefaultOctave) == 71);
  CHECK(noteForKey('K', kDefaultOctave) == 72);
  CHECK(noteForKey(';', kDefaultOctave) == 76);
  CHECK(noteForKey('A', 0) == 12);
  CHECK_FALSE(noteForKey('Q', 4).has_value());
  CHECK_FALSE(noteForKey('Z', 4).has_value());
  CHECK_FALSE(noteForKey(';', 9).has_value());  // 9*12+12+16 = 136 > 127
  CHECK(shiftOctave(4, -10) == kMinOctave);
  CHECK(shiftOctave(4, +10) == kMaxOctave);
  CHECK(shiftVelocity(100, +1) == 110);
  CHECK(shiftVelocity(120, +1) == 127);
  CHECK(shiftVelocity(15, -1) == 10);
}

TEST_CASE("settings: ida e volta pelo JSON") {
  ui::Settings s;
  s.audio.deviceId = L"{0.0.0.00000000}.{ção-1234}";
  s.audio.mode = platform::ShareMode::Exclusive;
  s.audio.sampleRate = 96000;
  s.audio.blockSize = 128;
  s.extraVst3Folders = {"D:\\VST3 ç", "E:\\Plugins"};
  s.extraClapFolders = {"D:\\CLAP ã"};
  s.extraLv2Folders = {"D:\\LV2 é", "E:\\Mais LV2"};
  s.audio.api = platform::AudioApi::KernelStreaming;
  s.disabledMidiInputs = {"Teclado ç", "Teclado ç (2)"};
  s.audio.input = platform::InputSource::Device;
  s.audio.inputDeviceId = L"{0.0.1.00000000}.{entrada-ç}";
  const std::string key = ui::calibrationKey(s.audio, 96000);
  s.setCalibration(key, 37);
  s.setCalibration("outra", -5);
  s.setCalibration(key, 41);  // a mesma chave substitui
  CHECK_FALSE(s.audioScrub);  // scrub de áudio: desligado por padrão
  s.audioScrub = true;
  const std::string json = ui::serializeSettings(s);

  ui::Settings back;
  REQUIRE(ui::parseSettings(json, back));
  CHECK(back.audio.deviceId == s.audio.deviceId);
  CHECK(back.audio.mode == platform::ShareMode::Exclusive);
  CHECK(back.audio.sampleRate == 96000);
  CHECK(back.audio.blockSize == 128);
  CHECK(back.extraVst3Folders == s.extraVst3Folders);
  CHECK(back.extraClapFolders == s.extraClapFolders);
  CHECK(back.extraLv2Folders == s.extraLv2Folders);
  CHECK(back.audio.api == platform::AudioApi::KernelStreaming);
  CHECK(back.disabledMidiInputs == s.disabledMidiInputs);
  CHECK(back.audio.input == platform::InputSource::Device);
  CHECK(back.audio.inputDeviceId == s.audio.inputDeviceId);
  CHECK(back.audioScrub);
  REQUIRE(back.inputCalibrations.size() == 2);
  REQUIRE(back.findCalibration(key) != nullptr);
  CHECK(back.findCalibration(key)->samples == 41);
  CHECK(back.findCalibration("outra")->samples == -5);
  // A chave muda com a taxa, a fonte e o dispositivo de entrada.
  CHECK(ui::calibrationKey(s.audio, 48000) != key);
  platform::AudioDeviceConfig loop = s.audio;
  loop.input = platform::InputSource::Loopback;
  CHECK(ui::calibrationKey(loop, 96000) != key);

  ui::Settings withBom;
  REQUIRE(ui::parseSettings("\xEF\xBB\xBF" + json, withBom));
  CHECK(withBom.audio.blockSize == 128);

  ui::Settings bad;
  CHECK_FALSE(ui::parseSettings("{\"format\": 99}", bad));
  CHECK_FALSE(ui::parseSettings("não é json", bad));
  // Bloco fora da faixa fica no padrão.
  REQUIRE(ui::parseSettings(R"({"format":1,"audio":{"blockSize":3}})", bad));
  CHECK(bad.audio.blockSize == 256);
  // Arquivo da etapa 2 (sem "api" nem "midi"): WASAPI, todas as entradas ligadas.
  CHECK(bad.audio.api == platform::AudioApi::Wasapi);
  CHECK(bad.disabledMidiInputs.empty());
  // Arquivo da etapa 4 (sem entrada): nenhuma entrada, sem calibração.
  CHECK(bad.audio.input == platform::InputSource::None);
  CHECK(bad.inputCalibrations.empty());
}
