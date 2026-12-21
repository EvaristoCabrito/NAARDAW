#pragma once

// Conjuntos de propriedades do OpenFX (OfxPropertySuiteV1, seção 8): cada
// objeto do host (o próprio host, descritores, instâncias, clips, imagens,
// parâmetros e os argumentos das ações) tem um conjunto com as propriedades
// da especificação já criadas com o valor padrão. O plugin lê e escreve por
// nome; ler uma propriedade que não existe é kOfxStatErrUnknown.

#include <ofxCore.h>
#include <ofxProperty.h>

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace naar::ofx {

class PropertySet {
 public:
  enum class Type : std::uint8_t { Pointer, String, Double, Int };

  struct Property {
    Type type = Type::Int;
    std::vector<void*> pointers;
    std::vector<std::string> strings;
    std::vector<double> doubles;
    std::vector<int> ints;
    bool fixed = false;  // dimensão fixa: não cresce com set num índice maior

    int dimension() const;
  };

  PropertySet() = default;
  PropertySet(const PropertySet&) = default;
  PropertySet& operator=(const PropertySet&) = default;

  OfxPropertySetHandle handle() { return reinterpret_cast<OfxPropertySetHandle>(this); }
  static PropertySet* from(OfxPropertySetHandle h);

  // Cria (ou troca) a propriedade com estes valores.
  void addPointer(const char* name, void* value);
  void addString(const char* name, const std::string& value);
  void addStrings(const char* name, std::vector<std::string> values, bool fixed = false);
  void addDouble(const char* name, double value);
  void addDoubles(const char* name, std::vector<double> values, bool fixed = true);
  void addInt(const char* name, int value);
  void addInts(const char* name, std::vector<int> values, bool fixed = true);
  // Copia as propriedades de outro conjunto (as que existem aqui são trocadas).
  void merge(const PropertySet& other);

  bool has(const char* name) const { return props_.count(name) != 0; }
  const Property* find(const char* name) const;
  Property* find(const char* name);

  // Leitura do lado do host (padrão se não existir).
  std::string string(const char* name, int index = 0, const std::string& fallback = {}) const;
  double number(const char* name, int index = 0, double fallback = 0.0) const;
  int integer(const char* name, int index = 0, int fallback = 0) const;
  void* pointer(const char* name, int index = 0) const;
  int dimension(const char* name) const;

  // A suíte do OFX.
  static const OfxPropertySuiteV1* suite();

  // Usado pela suíte.
  OfxStatus set(const char* name, int index, Type type, const void* value);
  OfxStatus get(const char* name, int index, Type type, void* value);
  OfxStatus reset(const char* name);

 private:
  std::map<std::string, Property, std::less<>> props_;
  std::map<std::string, Property, std::less<>> defaults_;  // para propReset
  std::uint32_t magic_ = kMagic;
  static constexpr std::uint32_t kMagic = 0x4E50524Fu;  // "NPRO"
};

}  // namespace naar::ofx
