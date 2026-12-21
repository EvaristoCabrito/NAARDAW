#include "ofx/properties.h"

#include <algorithm>

namespace naar::ofx {

namespace {

OfxStatus setPointer(OfxPropertySetHandle h, const char* p, int i, void* v) {
  PropertySet* s = PropertySet::from(h);
  return s == nullptr ? kOfxStatErrBadHandle
                      : s->set(p, i, PropertySet::Type::Pointer, static_cast<const void*>(&v));
}
OfxStatus setString(OfxPropertySetHandle h, const char* p, int i, const char* v) {
  PropertySet* s = PropertySet::from(h);
  return s == nullptr ? kOfxStatErrBadHandle : s->set(p, i, PropertySet::Type::String, v);
}
OfxStatus setDouble(OfxPropertySetHandle h, const char* p, int i, double v) {
  PropertySet* s = PropertySet::from(h);
  return s == nullptr ? kOfxStatErrBadHandle : s->set(p, i, PropertySet::Type::Double, &v);
}
OfxStatus setInt(OfxPropertySetHandle h, const char* p, int i, int v) {
  PropertySet* s = PropertySet::from(h);
  return s == nullptr ? kOfxStatErrBadHandle : s->set(p, i, PropertySet::Type::Int, &v);
}
template <typename T, PropertySet::Type K>
OfxStatus setN(OfxPropertySetHandle h, const char* p, int count, const T* v) {
  PropertySet* s = PropertySet::from(h);
  if (s == nullptr) {
    return kOfxStatErrBadHandle;
  }
  for (int i = 0; i < count; ++i) {
    OfxStatus st = kOfxStatOK;
    if constexpr (K == PropertySet::Type::String) {
      st = s->set(p, i, K, v[i]);
    } else {
      st = s->set(p, i, K, static_cast<const void*>(&v[i]));
    }
    if (st != kOfxStatOK) {
      return st;
    }
  }
  return kOfxStatOK;
}
OfxStatus setPointerN(OfxPropertySetHandle h, const char* p, int n, void* const* v) {
  return setN<void*, PropertySet::Type::Pointer>(h, p, n, v);
}
OfxStatus setStringN(OfxPropertySetHandle h, const char* p, int n, const char* const* v) {
  return setN<const char*, PropertySet::Type::String>(h, p, n, v);
}
OfxStatus setDoubleN(OfxPropertySetHandle h, const char* p, int n, const double* v) {
  return setN<double, PropertySet::Type::Double>(h, p, n, v);
}
OfxStatus setIntN(OfxPropertySetHandle h, const char* p, int n, const int* v) {
  return setN<int, PropertySet::Type::Int>(h, p, n, v);
}

OfxStatus getPointer(OfxPropertySetHandle h, const char* p, int i, void** v) {
  PropertySet* s = PropertySet::from(h);
  return s == nullptr ? kOfxStatErrBadHandle
                      : s->get(p, i, PropertySet::Type::Pointer, static_cast<void*>(v));
}
OfxStatus getString(OfxPropertySetHandle h, const char* p, int i, char** v) {
  PropertySet* s = PropertySet::from(h);
  return s == nullptr ? kOfxStatErrBadHandle
                      : s->get(p, i, PropertySet::Type::String, static_cast<void*>(v));
}
OfxStatus getDouble(OfxPropertySetHandle h, const char* p, int i, double* v) {
  PropertySet* s = PropertySet::from(h);
  return s == nullptr ? kOfxStatErrBadHandle : s->get(p, i, PropertySet::Type::Double, v);
}
OfxStatus getInt(OfxPropertySetHandle h, const char* p, int i, int* v) {
  PropertySet* s = PropertySet::from(h);
  return s == nullptr ? kOfxStatErrBadHandle : s->get(p, i, PropertySet::Type::Int, v);
}
template <typename T, PropertySet::Type K>
OfxStatus getN(OfxPropertySetHandle h, const char* p, int count, T* v) {
  PropertySet* s = PropertySet::from(h);
  if (s == nullptr) {
    return kOfxStatErrBadHandle;
  }
  for (int i = 0; i < count; ++i) {
    const OfxStatus st = s->get(p, i, K, static_cast<void*>(&v[i]));
    if (st != kOfxStatOK) {
      return st;
    }
  }
  return kOfxStatOK;
}
OfxStatus getPointerN(OfxPropertySetHandle h, const char* p, int n, void** v) {
  return getN<void*, PropertySet::Type::Pointer>(h, p, n, v);
}
OfxStatus getStringN(OfxPropertySetHandle h, const char* p, int n, char** v) {
  return getN<char*, PropertySet::Type::String>(h, p, n, v);
}
OfxStatus getDoubleN(OfxPropertySetHandle h, const char* p, int n, double* v) {
  return getN<double, PropertySet::Type::Double>(h, p, n, v);
}
OfxStatus getIntN(OfxPropertySetHandle h, const char* p, int n, int* v) {
  return getN<int, PropertySet::Type::Int>(h, p, n, v);
}
OfxStatus resetProp(OfxPropertySetHandle h, const char* p) {
  PropertySet* s = PropertySet::from(h);
  return s == nullptr ? kOfxStatErrBadHandle : s->reset(p);
}
OfxStatus getDimension(OfxPropertySetHandle h, const char* p, int* count) {
  PropertySet* s = PropertySet::from(h);
  if (s == nullptr) {
    return kOfxStatErrBadHandle;
  }
  const PropertySet::Property* prop = s->find(p);
  if (prop == nullptr) {
    return kOfxStatErrUnknown;
  }
  *count = prop->dimension();
  return kOfxStatOK;
}

const OfxPropertySuiteV1 kSuite = {setPointer, setString,  setDouble,   setInt,     setPointerN,
                                   setStringN, setDoubleN, setIntN,     getPointer, getString,
                                   getDouble,  getInt,     getPointerN, getStringN, getDoubleN,
                                   getIntN,    resetProp,  getDimension};

}  // namespace

int PropertySet::Property::dimension() const {
  switch (type) {
    case Type::Pointer:
      return static_cast<int>(pointers.size());
    case Type::String:
      return static_cast<int>(strings.size());
    case Type::Double:
      return static_cast<int>(doubles.size());
    case Type::Int:
      return static_cast<int>(ints.size());
  }
  return 0;
}

PropertySet* PropertySet::from(OfxPropertySetHandle h) {
  auto* s = reinterpret_cast<PropertySet*>(h);
  return s != nullptr && s->magic_ == kMagic ? s : nullptr;
}

const OfxPropertySuiteV1* PropertySet::suite() {
  return &kSuite;
}

void PropertySet::addPointer(const char* name, void* value) {
  Property p;
  p.type = Type::Pointer;
  p.pointers = {value};
  p.fixed = true;
  props_[name] = p;
  defaults_[name] = p;
}

void PropertySet::addString(const char* name, const std::string& value) {
  addStrings(name, {value}, true);
}

void PropertySet::addStrings(const char* name, std::vector<std::string> values, bool fixed) {
  Property p;
  p.type = Type::String;
  p.strings = std::move(values);
  p.fixed = fixed;
  props_[name] = p;
  defaults_[name] = p;
}

void PropertySet::addDouble(const char* name, double value) {
  addDoubles(name, {value}, true);
}

void PropertySet::addDoubles(const char* name, std::vector<double> values, bool fixed) {
  Property p;
  p.type = Type::Double;
  p.doubles = std::move(values);
  p.fixed = fixed;
  props_[name] = p;
  defaults_[name] = p;
}

void PropertySet::addInt(const char* name, int value) {
  addInts(name, {value}, true);
}

void PropertySet::addInts(const char* name, std::vector<int> values, bool fixed) {
  Property p;
  p.type = Type::Int;
  p.ints = std::move(values);
  p.fixed = fixed;
  props_[name] = p;
  defaults_[name] = p;
}

void PropertySet::merge(const PropertySet& other) {
  for (const auto& [name, p] : other.props_) {
    props_[name] = p;
    if (!defaults_.count(name)) {
      defaults_[name] = p;
    }
  }
}

const PropertySet::Property* PropertySet::find(const char* name) const {
  const auto it = props_.find(std::string_view(name != nullptr ? name : ""));
  return it == props_.end() ? nullptr : &it->second;
}

PropertySet::Property* PropertySet::find(const char* name) {
  const auto it = props_.find(std::string_view(name != nullptr ? name : ""));
  return it == props_.end() ? nullptr : &it->second;
}

std::string PropertySet::string(const char* name, int index, const std::string& fallback) const {
  const Property* p = find(name);
  return p != nullptr && p->type == Type::String && index < static_cast<int>(p->strings.size())
             ? p->strings[static_cast<std::size_t>(index)]
             : fallback;
}

double PropertySet::number(const char* name, int index, double fallback) const {
  const Property* p = find(name);
  if (p == nullptr || index < 0) {
    return fallback;
  }
  const auto i = static_cast<std::size_t>(index);
  if (p->type == Type::Double && i < p->doubles.size()) {
    return p->doubles[i];
  }
  if (p->type == Type::Int && i < p->ints.size()) {
    return p->ints[i];
  }
  return fallback;
}

int PropertySet::integer(const char* name, int index, int fallback) const {
  const Property* p = find(name);
  if (p == nullptr || index < 0) {
    return fallback;
  }
  const auto i = static_cast<std::size_t>(index);
  if (p->type == Type::Int && i < p->ints.size()) {
    return p->ints[i];
  }
  if (p->type == Type::Double && i < p->doubles.size()) {
    return static_cast<int>(p->doubles[i]);
  }
  return fallback;
}

void* PropertySet::pointer(const char* name, int index) const {
  const Property* p = find(name);
  return p != nullptr && p->type == Type::Pointer && index >= 0 &&
                 index < static_cast<int>(p->pointers.size())
             ? p->pointers[static_cast<std::size_t>(index)]
             : nullptr;
}

int PropertySet::dimension(const char* name) const {
  const Property* p = find(name);
  return p != nullptr ? p->dimension() : 0;
}

OfxStatus PropertySet::set(const char* name, int index, Type type, const void* value) {
  if (name == nullptr || index < 0) {
    return kOfxStatErrBadIndex;
  }
  Property* p = find(name);
  if (p == nullptr) {
    // Propriedade que o host não conhece: o plugin pode criar as suas (os
    // nomes do próprio plugin, em descritores e instâncias).
    Property np;
    np.type = type;
    p = &(props_[name] = np);
  }
  // Inteiro e double se convertem (plugins misturam os dois).
  if (p->type != type && !((p->type == Type::Double || p->type == Type::Int) &&
                           (type == Type::Double || type == Type::Int))) {
    return kOfxStatErrValue;
  }
  const auto i = static_cast<std::size_t>(index);
  if (p->fixed && index >= p->dimension()) {
    return kOfxStatErrBadIndex;
  }
  switch (p->type) {
    case Type::Pointer:
      if (i >= p->pointers.size()) {
        p->pointers.resize(i + 1, nullptr);
      }
      p->pointers[i] = *static_cast<void* const*>(value);
      break;
    case Type::String:
      if (i >= p->strings.size()) {
        p->strings.resize(i + 1);
      }
      p->strings[i] = value != nullptr ? static_cast<const char*>(value) : "";
      break;
    case Type::Double:
      if (i >= p->doubles.size()) {
        p->doubles.resize(i + 1, 0.0);
      }
      p->doubles[i] = type == Type::Double ? *static_cast<const double*>(value)
                                           : *static_cast<const int*>(value);
      break;
    case Type::Int:
      if (i >= p->ints.size()) {
        p->ints.resize(i + 1, 0);
      }
      p->ints[i] = type == Type::Int ? *static_cast<const int*>(value)
                                     : static_cast<int>(*static_cast<const double*>(value));
      break;
  }
  return kOfxStatOK;
}

OfxStatus PropertySet::get(const char* name, int index, Type type, void* value) {
  Property* p = find(name);
  if (p == nullptr) {
    return kOfxStatErrUnknown;
  }
  if (index < 0 || index >= p->dimension()) {
    return kOfxStatErrBadIndex;
  }
  const auto i = static_cast<std::size_t>(index);
  if (type == Type::Pointer && p->type == Type::Pointer) {
    *static_cast<void**>(value) = p->pointers[i];
  } else if (type == Type::String && p->type == Type::String) {
    // O ponteiro vale até a próxima mudança da propriedade.
    *static_cast<char**>(value) = p->strings[i].data();
  } else if (type == Type::Double && p->type == Type::Double) {
    *static_cast<double*>(value) = p->doubles[i];
  } else if (type == Type::Double && p->type == Type::Int) {
    *static_cast<double*>(value) = p->ints[i];
  } else if (type == Type::Int && p->type == Type::Int) {
    *static_cast<int*>(value) = p->ints[i];
  } else if (type == Type::Int && p->type == Type::Double) {
    *static_cast<int*>(value) = static_cast<int>(p->doubles[i]);
  } else {
    return kOfxStatErrValue;
  }
  return kOfxStatOK;
}

OfxStatus PropertySet::reset(const char* name) {
  Property* p = find(name);
  if (p == nullptr) {
    return kOfxStatErrUnknown;
  }
  if (const auto it = defaults_.find(std::string_view(name)); it != defaults_.end()) {
    *p = it->second;
  }
  return kOfxStatOK;
}

}  // namespace naar::ofx
