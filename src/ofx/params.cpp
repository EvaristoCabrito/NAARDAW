#include <ofxParam.h>

#include <algorithm>
#include <cfloat>
#include <climits>
#include <cmath>
#include <cstdarg>
#include <string>
#include <utility>
#include <vector>

#include "ofx/objects.h"

namespace naar::ofx {

namespace {

bool isNumericType(const std::string& t) {
  return t == kOfxParamTypeInteger || t == kOfxParamTypeDouble || t == kOfxParamTypeBoolean ||
         t == kOfxParamTypeChoice || t == kOfxParamTypeRGBA || t == kOfxParamTypeRGB ||
         t == kOfxParamTypeDouble2D || t == kOfxParamTypeInteger2D || t == kOfxParamTypeDouble3D ||
         t == kOfxParamTypeInteger3D;
}

bool isSupportedType(const std::string& t) {
  return isNumericType(t) || t == kOfxParamTypeString || t == kOfxParamTypeCustom ||
         t == kParamTypeStrChoice || t == kOfxParamTypeGroup || t == kOfxParamTypePage ||
         t == kOfxParamTypePushButton;
}

int dimensionOf(const std::string& t) {
  if (t == kOfxParamTypeRGBA) {
    return 4;
  }
  if (t == kOfxParamTypeRGB || t == kOfxParamTypeDouble3D || t == kOfxParamTypeInteger3D) {
    return 3;
  }
  if (t == kOfxParamTypeDouble2D || t == kOfxParamTypeInteger2D) {
    return 2;
  }
  if (isNumericType(t) || t == kOfxParamTypeString || t == kOfxParamTypeCustom ||
      t == kParamTypeStrChoice) {
    return 1;
  }
  return 0;
}

bool integerType(const std::string& t) {
  return t == kOfxParamTypeInteger || t == kOfxParamTypeBoolean || t == kOfxParamTypeChoice ||
         t == kOfxParamTypeInteger2D || t == kOfxParamTypeInteger3D;
}

// Faixa útil: finita e não absurda.
bool usable(double low, double high) {
  return std::isfinite(low) && std::isfinite(high) && low < high && std::abs(low) < 1e12 &&
         std::abs(high) < 1e12;
}

}  // namespace

Flicks framesToTime(double frames, Rational rate) {
  if (rate.num <= 0 || rate.den <= 0 || !std::isfinite(frames)) {
    return 0;
  }
  return static_cast<Flicks>(
      std::llround(frames * static_cast<double>(kFlicksPerSecond) * static_cast<double>(rate.den) /
                   static_cast<double>(rate.num)));
}

// --- Param ------------------------------------------------------------------

Param::Param(std::string type, std::string name) : type_(std::move(type)), name_(std::move(name)) {
  const int dim = dimensionOf(type_);
  props.addString(kOfxPropType, kOfxTypeParameter);
  props.addString(kOfxPropName, name_);
  props.addString(kOfxPropLabel, name_);
  props.addString(kOfxPropShortLabel, name_);
  props.addString(kOfxPropLongLabel, name_);
  props.addString(kOfxParamPropType, type_);
  props.addInt(kOfxParamPropSecret, 0);
  props.addString(kOfxParamPropHint, "");
  props.addString(kOfxParamPropScriptName, name_);
  props.addString(kOfxParamPropParent, "");
  props.addInt(kOfxParamPropEnabled, 1);
  props.addPointer(kOfxParamPropDataPtr, nullptr);
  props.addStrings(kOfxPropIcon, {"", ""}, true);
  if (type_ == kOfxParamTypeGroup) {
    props.addInt(kOfxParamPropGroupOpen, 1);
    return;
  }
  if (type_ == kOfxParamTypePage) {
    props.addStrings(kOfxParamPropPageChild, {});
    return;
  }
  props.addPointer(kOfxParamPropInteractV1, nullptr);
  props.addDoubles(kOfxParamPropInteractSize, {0.0, 0.0});
  props.addDouble(kOfxParamPropInteractSizeAspect, 1.0);
  props.addInts(kOfxParamPropInteractMinimumSize, {10, 10});
  props.addInts(kOfxParamPropInteractPreferedSize, {10, 10});
  props.addInt(kOfxParamPropHasHostOverlayHandle, 0);
  props.addInt(kOfxParamPropUseHostOverlayHandle, 0);
  if (type_ == kOfxParamTypePushButton) {
    return;
  }
  // Parâmetros com valor.
  props.addInt(kOfxParamPropAnimates, type_ == kOfxParamTypeString ||
                                              type_ == kOfxParamTypeCustom ||
                                              type_ == kParamTypeStrChoice
                                          ? 0
                                          : 1);
  props.addInt(kOfxParamPropIsAnimating, 0);
  props.addInt(kOfxParamPropIsAutoKeying, 0);
  props.addInt(kOfxParamPropPersistant, 1);
  props.addInt(kOfxParamPropEvaluateOnChange, 1);
  props.addInt(kOfxParamPropPluginMayWrite, 0);
  props.addInt(kOfxParamPropCanUndo, 1);
  props.addString(kOfxParamPropCacheInvalidation, kOfxParamInvalidateValueChange);
  if (type_ == kOfxParamTypeString) {
    props.addString(kOfxParamPropDefault, "");
    props.addString(kOfxParamPropStringMode, kOfxParamStringIsSingleLine);
    props.addInt(kOfxParamPropStringFilePathExists, 1);
    return;
  }
  if (type_ == kOfxParamTypeCustom) {
    props.addString(kOfxParamPropDefault, "");
    props.addPointer(kOfxParamPropCustomInterpCallbackV1, nullptr);
    return;
  }
  if (type_ == kParamTypeStrChoice) {
    props.addString(kOfxParamPropDefault, "");
    props.addStrings(kOfxParamPropChoiceOption, {});
    props.addStrings(kParamPropChoiceEnum, {});
    return;
  }
  const auto d = static_cast<std::size_t>(dim);
  if (integerType(type_)) {
    props.addInts(kOfxParamPropDefault, std::vector<int>(d, 0));
    if (type_ == kOfxParamTypeChoice) {
      props.addStrings(kOfxParamPropChoiceOption, {});
    } else if (type_ != kOfxParamTypeBoolean) {
      props.addInts(kOfxParamPropMin, std::vector<int>(d, INT_MIN));
      props.addInts(kOfxParamPropMax, std::vector<int>(d, INT_MAX));
      props.addInts(kOfxParamPropDisplayMin, std::vector<int>(d, INT_MIN));
      props.addInts(kOfxParamPropDisplayMax, std::vector<int>(d, INT_MAX));
    }
  } else {
    const bool colour = type_ == kOfxParamTypeRGBA || type_ == kOfxParamTypeRGB;
    props.addDoubles(kOfxParamPropDefault, std::vector<double>(d, 0.0));
    props.addDoubles(kOfxParamPropMin, std::vector<double>(d, colour ? 0.0 : -DBL_MAX));
    props.addDoubles(kOfxParamPropMax, std::vector<double>(d, colour ? 1.0 : DBL_MAX));
    props.addDoubles(kOfxParamPropDisplayMin, std::vector<double>(d, colour ? 0.0 : -DBL_MAX));
    props.addDoubles(kOfxParamPropDisplayMax, std::vector<double>(d, colour ? 1.0 : DBL_MAX));
    props.addDouble(kOfxParamPropIncrement, 1.0);
    props.addInt(kOfxParamPropDigits, 2);
    if (!colour) {
      props.addString(kOfxParamPropDoubleType, kOfxParamDoubleTypePlain);
      props.addString(kOfxParamPropDefaultCoordinateSystem, kOfxParamCoordinatesCanonical);
    }
  }
  if (dim > 1) {
    static const char* const kLabels[4][4] = {
        {"", "", "", ""}, {"x", "y", "", ""}, {"x", "y", "z", ""}, {"r", "g", "b", "a"}};
    const bool colour = type_ == kOfxParamTypeRGBA || type_ == kOfxParamTypeRGB;
    std::vector<std::string> labels;
    labels.reserve(static_cast<std::size_t>(dim));
    for (int i = 0; i < dim; ++i) {
      labels.emplace_back(colour ? kLabels[3][i] : kLabels[dim - 1][i]);
    }
    props.addStrings(kOfxParamPropDimensionLabel, std::move(labels), true);
  }
}

Param* Param::from(OfxParamHandle h) {
  auto* p = reinterpret_cast<Param*>(h);
  return p != nullptr && p->magic_ == kMagic ? p : nullptr;
}

int Param::dimension() const {
  return dimensionOf(type_);
}

bool Param::isText() const {
  return type_ == kOfxParamTypeString || type_ == kOfxParamTypeCustom ||
         type_ == kParamTypeStrChoice;
}

bool Param::isInteger() const {
  return integerType(type_);
}

std::vector<std::string> Param::options() const {
  const PropertySet::Property* p = props.find(kOfxParamPropChoiceOption);
  return p != nullptr ? p->strings : std::vector<std::string>{};
}

std::vector<std::string> Param::optionValues() const {
  const PropertySet::Property* p = props.find(kParamPropChoiceEnum);
  return p != nullptr ? p->strings : std::vector<std::string>{};
}

ParamRange Param::range(int component) const {
  ParamRange r;
  r.integer = isInteger();
  if (type_ == kOfxParamTypeBoolean) {
    return {0.0, 1.0, true};
  }
  if (type_ == kOfxParamTypeChoice) {
    return {0.0, std::max(static_cast<double>(options().size()) - 1.0, 1.0), true};
  }
  const double dlo = props.number(kOfxParamPropDisplayMin, component, 0.0);
  const double dhi = props.number(kOfxParamPropDisplayMax, component, 1.0);
  const double lo = props.number(kOfxParamPropMin, component, 0.0);
  const double hi = props.number(kOfxParamPropMax, component, 1.0);
  if (usable(dlo, dhi) && (!r.integer || (dlo > INT_MIN && dhi < INT_MAX))) {
    r.low = dlo;
    r.high = dhi;
  } else if (usable(lo, hi) && (!r.integer || (lo > INT_MIN && hi < INT_MAX))) {
    r.low = lo;
    r.high = hi;
  } else {
    // Sem faixa declarada: em volta do padrão.
    const double def = props.number(kOfxParamPropDefault, component, 0.0);
    const double span = std::max(std::abs(def), 1.0) * 10.0;
    r.low = def - span;
    r.high = def + span;
  }
  return r;
}

double Param::fromUnit(int component, double unit) const {
  const ParamRange r = range(component);
  const double v = r.low + std::clamp(unit, 0.0, 1.0) * (r.high - r.low);
  return r.integer ? std::round(v) : v;
}

double Param::numberAt(int component, double time) const {
  if (forced_) {
    return *forced_;
  }
  const auto c = static_cast<std::size_t>(component);
  if (c < curves_.size() && !curves_[c].empty()) {
    return fromUnit(component, curveAt(curves_[c], framesToTime(time, rate_)));
  }
  return c < numbers_.size() ? numbers_[c] : 0.0;
}

void Param::setNumber(int component, double value) {
  const auto c = static_cast<std::size_t>(component);
  if (c >= numbers_.size() || !std::isfinite(value)) {
    return;
  }
  if (isInteger()) {
    value = std::round(value);
  }
  // Os limites rígidos do plugin valem para o valor fixo.
  const double lo = props.number(kOfxParamPropMin, component, -DBL_MAX);
  const double hi = props.number(kOfxParamPropMax, component, DBL_MAX);
  if (type_ == kOfxParamTypeBoolean) {
    value = value != 0.0 ? 1.0 : 0.0;
  } else if (type_ == kOfxParamTypeChoice) {
    value = std::clamp(value, 0.0, std::max(static_cast<double>(options().size()) - 1.0, 0.0));
  } else if (lo <= hi) {
    value = std::clamp(value, lo, hi);
  }
  numbers_[c] = value;
}

void Param::setNumbers(std::vector<double> values) {
  for (int i = 0; i < dimension() && i < static_cast<int>(values.size()); ++i) {
    setNumber(i, values[static_cast<std::size_t>(i)]);
  }
}

void Param::setCurve(int component, std::vector<CurvePoint> points) {
  if (component < 0 || component >= dimension() || isText()) {
    return;
  }
  const auto c = static_cast<std::size_t>(component);
  if (curves_.size() <= c) {
    curves_.resize(c + 1);
  }
  curves_[c] = std::move(points);
  props.addInt(kOfxParamPropIsAnimating, animating() ? 1 : 0);
}

bool Param::animating() const {
  return std::any_of(curves_.begin(), curves_.end(),
                     [](const std::vector<CurvePoint>& c) { return !c.empty(); });
}

std::vector<double> Param::keyTimes() const {
  std::vector<double> times;
  const double fps =
      rate_.den > 0 ? static_cast<double>(rate_.num) / static_cast<double>(rate_.den) : 30.0;
  for (const auto& curve : curves_) {
    for (const CurvePoint& p : curve) {
      times.push_back(static_cast<double>(p.time) * fps / static_cast<double>(kFlicksPerSecond));
    }
  }
  std::sort(times.begin(), times.end());
  times.erase(std::unique(times.begin(), times.end()), times.end());
  return times;
}

void Param::resetToDefault() {
  const int dim = dimension();
  if (isText()) {
    text_ = props.string(kOfxParamPropDefault);
    return;
  }
  numbers_.assign(static_cast<std::size_t>(dim), 0.0);
  for (int i = 0; i < dim; ++i) {
    numbers_[static_cast<std::size_t>(i)] = props.number(kOfxParamPropDefault, i, 0.0);
  }
}

// --- ParamSet ---------------------------------------------------------------

ParamSet::ParamSet() {
  props.addStrings(kOfxPluginPropParamPageOrder, {});
}

ParamSet* ParamSet::from(OfxParamSetHandle h) {
  auto* s = reinterpret_cast<ParamSet*>(h);
  return s != nullptr && s->magic_ == kMagic ? s : nullptr;
}

Param* ParamSet::find(const std::string& name) {
  for (const auto& p : params_) {
    if (p->name() == name) {
      return p.get();
    }
  }
  return nullptr;
}

const Param* ParamSet::find(const std::string& name) const {
  for (const auto& p : params_) {
    if (p->name() == name) {
      return p.get();
    }
  }
  return nullptr;
}

Param* ParamSet::define(const std::string& type, const std::string& name, OfxStatus* status) {
  if (!isSupportedType(type)) {
    *status = kOfxStatErrUnsupported;  // paramétrico: suíte que o host não dá
    return nullptr;
  }
  if (find(name) != nullptr) {
    *status = kOfxStatErrExists;
    return nullptr;
  }
  params_.push_back(std::make_unique<Param>(type, name));
  *status = kOfxStatOK;
  return params_.back().get();
}

void ParamSet::copyFrom(const ParamSet& descriptor, Rational rate, const double projectSize[2]) {
  props.merge(descriptor.props);
  for (const auto& d : descriptor.params_) {
    auto p = std::make_unique<Param>(d->type(), d->name());
    p->props.merge(d->props);
    p->setFrameRate(rate);
    if (!p->isText() &&
        p->props.string(kOfxParamPropDefaultCoordinateSystem) == kOfxParamCoordinatesNormalised) {
      // Quais componentes são x e quais são y no quadro (o deslocamento do
      // projeto é zero).
      const std::string type = p->props.string(kOfxParamPropDoubleType);
      const bool xy = type == kOfxParamDoubleTypeXY || type == kOfxParamDoubleTypeXYAbsolute;
      const bool x = xy || type == kOfxParamDoubleTypeX || type == kOfxParamDoubleTypeXAbsolute;
      const bool y = type == kOfxParamDoubleTypeY || type == kOfxParamDoubleTypeYAbsolute;
      if (PropertySet::Property* def = p->props.find(kOfxParamPropDefault);
          def != nullptr && def->type == PropertySet::Type::Double) {
        if ((x || y) && !def->doubles.empty()) {
          def->doubles[0] *= x ? projectSize[0] : projectSize[1];
        }
        if (xy && def->doubles.size() > 1) {
          def->doubles[1] *= projectSize[1];
        }
      }
    }
    p->resetToDefault();
    params_.push_back(std::move(p));
  }
}

// --- Suíte de parâmetros ----------------------------------------------------

namespace {

OfxStatus paramDefine(OfxParamSetHandle set, const char* type, const char* name,
                      OfxPropertySetHandle* props) {
  ParamSet* s = ParamSet::from(set);
  if (s == nullptr || type == nullptr || name == nullptr) {
    return kOfxStatErrBadHandle;
  }
  OfxStatus st = kOfxStatOK;
  Param* p = s->define(type, name, &st);
  if (p != nullptr && props != nullptr) {
    *props = p->props.handle();
  }
  return st;
}

OfxStatus paramGetHandle(OfxParamSetHandle set, const char* name, OfxParamHandle* param,
                         OfxPropertySetHandle* props) {
  ParamSet* s = ParamSet::from(set);
  if (s == nullptr || name == nullptr) {
    return kOfxStatErrBadHandle;
  }
  Param* p = s->find(name);
  if (p == nullptr) {
    return kOfxStatErrUnknown;
  }
  if (param != nullptr) {
    *param = p->handle();
  }
  if (props != nullptr) {
    *props = p->props.handle();
  }
  return kOfxStatOK;
}

OfxStatus paramSetGetPropertySet(OfxParamSetHandle set, OfxPropertySetHandle* props) {
  ParamSet* s = ParamSet::from(set);
  if (s == nullptr || props == nullptr) {
    return kOfxStatErrBadHandle;
  }
  *props = s->props.handle();
  return kOfxStatOK;
}

OfxStatus paramGetPropertySet(OfxParamHandle param, OfxPropertySetHandle* props) {
  Param* p = Param::from(param);
  if (p == nullptr || props == nullptr) {
    return kOfxStatErrBadHandle;
  }
  *props = p->props.handle();
  return kOfxStatOK;
}

// Escreve o valor de `p` no tempo `time` nos ponteiros de `args`.
OfxStatus writeValue(Param* p, double time, va_list args) {
  const int dim = p->dimension();
  if (dim == 0) {
    return kOfxStatErrBadHandle;
  }
  if (p->isText()) {
    // Só vale até a próxima mudança do valor, como na especificação.
    *va_arg(args, const char**) = p->text().c_str();
    return kOfxStatOK;
  }
  for (int i = 0; i < dim; ++i) {
    const double v = p->numberAt(i, time);
    if (p->isInteger()) {
      *va_arg(args, int*) = static_cast<int>(v);
    } else {
      *va_arg(args, double*) = v;
    }
  }
  return kOfxStatOK;
}

OfxStatus readValue(Param* p, va_list args) {
  const int dim = p->dimension();
  if (dim == 0) {
    return kOfxStatErrBadHandle;
  }
  if (p->isText()) {
    const char* s = va_arg(args, const char*);
    p->setText(s != nullptr ? s : "");
    return kOfxStatOK;
  }
  for (int i = 0; i < dim; ++i) {
    // int e double chegam promovidos no va_list.
    p->setNumber(i, p->isInteger() ? static_cast<double>(va_arg(args, int)) : va_arg(args, double));
  }
  return kOfxStatOK;
}

OfxStatus paramGetValue(OfxParamHandle param, ...) {
  Param* p = Param::from(param);
  if (p == nullptr) {
    return kOfxStatErrBadHandle;
  }
  va_list args;
  va_start(args, param);
  // Sem tempo: o valor fixo, ou a curva no quadro 0.
  const OfxStatus st = writeValue(p, 0.0, args);
  va_end(args);
  return st;
}

OfxStatus paramGetValueAtTime(OfxParamHandle param, OfxTime time, ...) {
  Param* p = Param::from(param);
  if (p == nullptr) {
    return kOfxStatErrBadHandle;
  }
  va_list args;
  va_start(args, time);
  const OfxStatus st = writeValue(p, time, args);
  va_end(args);
  return st;
}

OfxStatus paramGetDerivative(OfxParamHandle param, OfxTime time, ...) {
  Param* p = Param::from(param);
  if (p == nullptr || p->isText() || p->dimension() == 0) {
    return kOfxStatErrBadHandle;
  }
  va_list args;
  va_start(args, time);
  for (int i = 0; i < p->dimension(); ++i) {
    constexpr double kStep = 0.01;
    *va_arg(args, double*) =
        (p->numberAt(i, time + kStep) - p->numberAt(i, time - kStep)) / (2.0 * kStep);
  }
  va_end(args);
  return kOfxStatOK;
}

OfxStatus paramGetIntegral(OfxParamHandle param, OfxTime time1, OfxTime time2, ...) {
  Param* p = Param::from(param);
  if (p == nullptr || p->isText() || p->dimension() == 0) {
    return kOfxStatErrBadHandle;
  }
  va_list args;
  va_start(args, time2);
  for (int i = 0; i < p->dimension(); ++i) {
    // Trapézios de um décimo de quadro.
    const int steps = std::clamp(static_cast<int>(std::abs(time2 - time1) * 10.0), 1, 100000);
    const double h = (time2 - time1) / steps;
    double sum = 0.0;
    for (int k = 0; k < steps; ++k) {
      sum += (p->numberAt(i, time1 + h * k) + p->numberAt(i, time1 + h * (k + 1))) * 0.5 * h;
    }
    *va_arg(args, double*) = sum;
  }
  va_end(args);
  return kOfxStatOK;
}

OfxStatus paramSetValue(OfxParamHandle param, ...) {
  Param* p = Param::from(param);
  if (p == nullptr) {
    return kOfxStatErrBadHandle;
  }
  va_list args;
  va_start(args, param);
  const OfxStatus st = readValue(p, args);
  va_end(args);
  return st;
}

OfxStatus paramSetValueAtTime(OfxParamHandle param, OfxTime time, ...) {
  Param* p = Param::from(param);
  if (p == nullptr) {
    return kOfxStatErrBadHandle;
  }
  // As curvas vêm do projeto; o plugin muda o valor fixo da instância.
  va_list args;
  va_start(args, time);
  const OfxStatus st = readValue(p, args);
  va_end(args);
  return st;
}

OfxStatus paramGetNumKeys(OfxParamHandle param, unsigned int* count) {
  Param* p = Param::from(param);
  if (p == nullptr || count == nullptr) {
    return kOfxStatErrBadHandle;
  }
  *count = static_cast<unsigned int>(p->keyTimes().size());
  return kOfxStatOK;
}

OfxStatus paramGetKeyTime(OfxParamHandle param, unsigned int nth, OfxTime* time) {
  Param* p = Param::from(param);
  if (p == nullptr || time == nullptr) {
    return kOfxStatErrBadHandle;
  }
  const std::vector<double> keys = p->keyTimes();
  if (nth >= keys.size()) {
    return kOfxStatErrBadIndex;
  }
  *time = keys[nth];
  return kOfxStatOK;
}

OfxStatus paramGetKeyIndex(OfxParamHandle param, OfxTime time, int direction, int* index) {
  Param* p = Param::from(param);
  if (p == nullptr || index == nullptr) {
    return kOfxStatErrBadHandle;
  }
  const std::vector<double> keys = p->keyTimes();
  for (int i = 0; i < static_cast<int>(keys.size()); ++i) {
    const double k = keys[static_cast<std::size_t>(i)];
    if ((direction == 0 && std::abs(k - time) < 1e-9) || (direction > 0 && k > time)) {
      *index = i;
      return kOfxStatOK;
    }
  }
  if (direction < 0) {
    for (int i = static_cast<int>(keys.size()) - 1; i >= 0; --i) {
      if (keys[static_cast<std::size_t>(i)] < time) {
        *index = i;
        return kOfxStatOK;
      }
    }
  }
  return kOfxStatFailed;
}

OfxStatus paramDeleteKey(OfxParamHandle param, OfxTime /*time*/) {
  // As curvas pertencem ao projeto: o plugin não as apaga.
  return Param::from(param) == nullptr ? kOfxStatErrBadHandle : kOfxStatErrBadIndex;
}

OfxStatus paramDeleteAllKeys(OfxParamHandle param) {
  return Param::from(param) == nullptr ? kOfxStatErrBadHandle : kOfxStatOK;
}

OfxStatus paramCopy(OfxParamHandle to, OfxParamHandle from, OfxTime /*offset*/,
                    const OfxRangeD* /*range*/) {
  Param* a = Param::from(to);
  Param* b = Param::from(from);
  if (a == nullptr || b == nullptr || a->type() != b->type()) {
    return kOfxStatErrBadHandle;
  }
  a->setNumbers(b->numbers());
  a->setText(b->text());
  return kOfxStatOK;
}

OfxStatus paramEditBegin(OfxParamSetHandle set, const char* /*name*/) {
  return ParamSet::from(set) == nullptr ? kOfxStatErrBadHandle : kOfxStatOK;
}

OfxStatus paramEditEnd(OfxParamSetHandle set) {
  return ParamSet::from(set) == nullptr ? kOfxStatErrBadHandle : kOfxStatOK;
}

const OfxParameterSuiteV1 kParameterSuite = {
    paramDefine,      paramGetHandle,      paramSetGetPropertySet, paramGetPropertySet,
    paramGetValue,    paramGetValueAtTime, paramGetDerivative,     paramGetIntegral,
    paramSetValue,    paramSetValueAtTime, paramGetNumKeys,        paramGetKeyTime,
    paramGetKeyIndex, paramDeleteKey,      paramDeleteAllKeys,     paramCopy,
    paramEditBegin,   paramEditEnd};

}  // namespace

const OfxParameterSuiteV1* parameterSuite() {
  return &kParameterSuite;
}

}  // namespace naar::ofx
