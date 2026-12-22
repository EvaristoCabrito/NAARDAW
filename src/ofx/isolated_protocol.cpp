#include "ofx/isolated_protocol.h"

namespace naar::ofx::isolation {

namespace {

using sandbox::Reader;
using sandbox::Writer;

void writeNumbers(Writer& w, const std::vector<double>& v) {
  w.u32(static_cast<std::uint32_t>(v.size()));
  for (const double x : v) {
    w.f64(x);
  }
}

std::vector<double> readNumbers(Reader& r) {
  const std::uint32_t n = r.u32();
  std::vector<double> v;
  for (std::uint32_t i = 0; i < n && r.ok(); ++i) {
    v.push_back(r.f64());
  }
  return v;
}

void writeStrings(Writer& w, const std::vector<std::string>& v) {
  w.u32(static_cast<std::uint32_t>(v.size()));
  for (const std::string& s : v) {
    w.str(s);
  }
}

std::vector<std::string> readStrings(Reader& r) {
  const std::uint32_t n = r.u32();
  std::vector<std::string> v;
  for (std::uint32_t i = 0; i < n && r.ok(); ++i) {
    v.push_back(r.str());
  }
  return v;
}

}  // namespace

void write(Writer& w, const video::EffectRef& e) {
  w.u64(e.slot);
  w.str(e.pluginId);
  w.i32(e.versionMajor);
  w.str(e.path);
  write(w, e.params);
  w.u32(static_cast<std::uint32_t>(e.curves.size()));
  for (const video::ParamCurve& c : e.curves) {
    w.str(c.name);
    w.i32(c.component);
    w.u32(static_cast<std::uint32_t>(c.points.size()));
    for (const CurvePoint& p : c.points) {
      w.i64(p.time);
      w.f64(p.value);
      w.u8(static_cast<std::uint8_t>(p.curve));
    }
  }
  w.u8(e.general ? 1 : 0);
  w.u8(e.isolated ? 1 : 0);
  w.u32(static_cast<std::uint32_t>(e.inputs.size()));
  for (const video::EffectInput& i : e.inputs) {
    w.str(i.clip);
    w.i32(i.track);
  }
}

video::EffectRef readEffect(Reader& r) {
  video::EffectRef e;
  e.slot = r.u64();
  e.pluginId = r.str();
  e.versionMajor = r.i32();
  e.path = r.str();
  e.params = readSettings(r);
  const std::uint32_t curves = r.u32();
  for (std::uint32_t i = 0; i < curves && r.ok(); ++i) {
    video::ParamCurve c;
    c.name = r.str();
    c.component = r.i32();
    const std::uint32_t points = r.u32();
    for (std::uint32_t k = 0; k < points && r.ok(); ++k) {
      CurvePoint p;
      p.time = r.i64();
      p.value = r.f64();
      p.curve = static_cast<CurveShape>(r.u8());
      c.points.push_back(p);
    }
    e.curves.push_back(std::move(c));
  }
  e.general = r.u8() != 0;
  e.isolated = r.u8() != 0;
  const std::uint32_t inputs = r.u32();
  for (std::uint32_t i = 0; i < inputs && r.ok(); ++i) {
    video::EffectInput in;
    in.clip = r.str();
    in.track = r.i32();
    e.inputs.push_back(std::move(in));
  }
  return e;
}

void write(Writer& w, const video::EffectHost::Setup& s) {
  w.u8(static_cast<std::uint8_t>(s.context));
  w.i32(s.projectWidth);
  w.i32(s.projectHeight);
  w.i64(s.frameRate.num);
  w.i64(s.frameRate.den);
  w.i64(s.firstFrame);
  w.i64(s.frames);
  w.i32(s.sourceWidth);
  w.i32(s.sourceHeight);
}

video::EffectHost::Setup readSetup(Reader& r) {
  video::EffectHost::Setup s;
  s.context = static_cast<video::EffectHost::Context>(r.u8());
  s.projectWidth = r.i32();
  s.projectHeight = r.i32();
  s.frameRate.num = r.i64();
  s.frameRate.den = r.i64();
  s.firstFrame = r.i64();
  s.frames = r.i64();
  s.sourceWidth = r.i32();
  s.sourceHeight = r.i32();
  return s;
}

void write(Writer& w, const std::vector<video::ParamSetting>& values) {
  w.u32(static_cast<std::uint32_t>(values.size()));
  for (const video::ParamSetting& v : values) {
    w.str(v.name);
    writeNumbers(w, v.numbers);
    w.str(v.text);
  }
}

std::vector<video::ParamSetting> readSettings(Reader& r) {
  const std::uint32_t n = r.u32();
  std::vector<video::ParamSetting> values;
  for (std::uint32_t i = 0; i < n && r.ok(); ++i) {
    video::ParamSetting v;
    v.name = r.str();
    v.numbers = readNumbers(r);
    v.text = r.str();
    values.push_back(std::move(v));
  }
  return values;
}

void write(Writer& w, const std::vector<ParamInfo>& params) {
  w.u32(static_cast<std::uint32_t>(params.size()));
  for (const ParamInfo& p : params) {
    w.str(p.name);
    w.str(p.label);
    w.str(p.hint);
    w.str(p.parent);
    w.u8(static_cast<std::uint8_t>(p.kind));
    w.i32(p.dimension);
    w.u8(p.secret ? 1 : 0);
    w.u8(p.enabled ? 1 : 0);
    w.u8(p.animates ? 1 : 0);
    writeNumbers(w, p.defaults);
    w.str(p.defaultText);
    writeNumbers(w, p.low);
    writeNumbers(w, p.high);
    w.u8(p.integer ? 1 : 0);
    writeStrings(w, p.options);
    writeStrings(w, p.optionValues);
    writeStrings(w, p.dimensionLabels);
    w.i32(p.digits);
    w.u8(p.multiline ? 1 : 0);
  }
}

std::vector<ParamInfo> readParams(Reader& r) {
  const std::uint32_t n = r.u32();
  std::vector<ParamInfo> params;
  for (std::uint32_t i = 0; i < n && r.ok(); ++i) {
    ParamInfo p;
    p.name = r.str();
    p.label = r.str();
    p.hint = r.str();
    p.parent = r.str();
    p.kind = static_cast<ParamKind>(r.u8());
    p.dimension = r.i32();
    p.secret = r.u8() != 0;
    p.enabled = r.u8() != 0;
    p.animates = r.u8() != 0;
    p.defaults = readNumbers(r);
    p.defaultText = r.str();
    p.low = readNumbers(r);
    p.high = readNumbers(r);
    p.integer = r.u8() != 0;
    p.options = readStrings(r);
    p.optionValues = readStrings(r);
    p.dimensionLabels = readStrings(r);
    p.digits = r.i32();
    p.multiline = r.u8() != 0;
    params.push_back(std::move(p));
  }
  return params;
}

void write(Writer& w, const ImageSlot& s) {
  w.i32(s.width);
  w.i32(s.height);
  w.u64(s.offset);
}

ImageSlot readImageSlot(Reader& r) {
  ImageSlot s;
  s.width = r.i32();
  s.height = r.i32();
  s.offset = r.u64();
  return s;
}

}  // namespace naar::ofx::isolation
