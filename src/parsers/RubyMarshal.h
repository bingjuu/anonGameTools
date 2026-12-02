#pragma once

#include <QString>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

namespace parsers::ruby {

constexpr uint32_t kInvalidNode = std::numeric_limits<uint32_t>::max();
constexpr uint32_t kInvalidSymbol = std::numeric_limits<uint32_t>::max();

enum class ValueKind : uint8_t {
    Nil = 0,
    Bool,
    Int,
    Float,
    String,
    Symbol,
    Array,
    Hash,
    Object,
    UserDefined,
    ClassRef,
    Link
};

enum class StringEncoding : uint8_t {
    Unknown = 0,
    Utf8,
    Binary,
    ShiftJis
};

struct MarshalValue {
    ValueKind kind = ValueKind::Nil;
    bool boolVal = false;
    StringEncoding encoding = StringEncoding::Unknown;
    uint8_t rawTag = 0;
    bool registersObject = false;
    bool hasIvarWrapper = false;
    uint8_t regexpOpts = 0;
    uint8_t bignumSign = 0;
    int64_t intVal = 0;
    double floatVal = 0.0;
    uint32_t symId = kInvalidSymbol;
    uint32_t dataIndex = 0;
    uint32_t count = 0;
    uint32_t extraIvarStart = 0;
    uint32_t extraIvarCount = 0;
    uint32_t defaultValueNode = kInvalidNode;
    uint32_t rawBlobIndex = kInvalidNode;
    uint32_t wrapperStart = 0;
    uint32_t wrapperCount = 0;
    uint32_t userMarshalClassSym = kInvalidSymbol;
    uint32_t userMarshalInnerNode = kInvalidNode;
};

struct WrapperEntry {
    uint8_t tag = 0; // 'C' or 'e'
    uint32_t symId = kInvalidSymbol;
};

struct SymbolMeta {
    bool hasIvar = false;
    uint32_t extraIvarStart = 0;
    uint32_t extraIvarCount = 0;
};

struct IvarEntry {
    uint32_t symId = kInvalidSymbol;
    uint32_t valueNode = kInvalidNode;
};

struct HashEntry {
    uint32_t keyNode = kInvalidNode;
    uint32_t valueNode = kInvalidNode;
};

// Arena-backed Ruby Marshal 4.8 document: compact, cache-friendly, cycle-safe.
struct MarshalDoc {
    uint32_t rootNode = kInvalidNode;
    std::vector<MarshalValue> nodes;
    std::vector<std::string> symbols;
    std::vector<SymbolMeta> symbolMeta;
    std::vector<std::string> blobs;
    std::vector<uint32_t> arrayItems;
    std::vector<IvarEntry> ivars;
    std::vector<HashEntry> hashEntries;
    std::vector<WrapperEntry> wrappers;

    static bool parse(const uint8_t *data, size_t size, MarshalDoc &out, QString *errorOut = nullptr);

    bool setStringValue(uint32_t nodeIdx, const QString &utf8Text, bool emitRuby19Utf8Ivar);
    bool serialize(std::vector<uint8_t> &outBytes, QString *errorOut = nullptr) const;

    const MarshalValue *root() const { return resolve(rootNode); }
    const MarshalValue *resolve(uint32_t nodeIdx) const;
    uint32_t findSymbolId(std::string_view name) const;
    std::string_view symbolName(uint32_t symId) const;
    std::string_view stringBytes(const MarshalValue &v) const;
    QString decodeString(const MarshalValue &v) const;
    std::string_view objectClassName(const MarshalValue &v) const;

    uint32_t objectIvarNode(const MarshalValue &obj, uint32_t symId) const;
    uint32_t objectIvarNode(const MarshalValue &obj, std::string_view ivarName) const;
    const MarshalValue *objectIvar(const MarshalValue &obj, uint32_t symId) const;
    const MarshalValue *objectIvar(const MarshalValue &obj, std::string_view ivarName) const;
};

} // namespace parsers::ruby
