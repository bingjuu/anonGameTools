#include "RubyMarshal.h"

#include <QByteArray>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace parsers::ruby {
namespace {

constexpr int kMaxDepth = 128;
constexpr size_t kMaxNodes = 4500000;
constexpr size_t kMaxSymbols = 500000;
constexpr size_t kMaxBlobBytes = 128u * 1024u * 1024u;

bool isValidUtf8(std::string_view sv)
{
    const auto *s = reinterpret_cast<const uint8_t *>(sv.data());
    size_t i = 0;
    const size_t n = sv.size();
    while (i < n) {
        const uint8_t c = s[i];
        if (c < 0x80) {
            ++i;
        } else if ((c & 0xE0) == 0xC0) {
            if (i + 1 >= n || (s[i + 1] & 0xC0) != 0x80 || c < 0xC2) return false;
            i += 2;
        } else if ((c & 0xF0) == 0xE0) {
            if (i + 2 >= n || (s[i + 1] & 0xC0) != 0x80 || (s[i + 2] & 0xC0) != 0x80) return false;
            if (c == 0xE0 && s[i + 1] < 0xA0) return false;
            i += 3;
        } else if ((c & 0xF8) == 0xF0) {
            if (i + 3 >= n || (s[i + 1] & 0xC0) != 0x80 || (s[i + 2] & 0xC0) != 0x80 || (s[i + 3] & 0xC0) != 0x80) return false;
            if (c > 0xF4 || (c == 0xF0 && s[i + 1] < 0x90) || (c == 0xF4 && s[i + 1] > 0x8F)) return false;
            i += 4;
        } else {
            return false;
        }
    }
    return true;
}

QString decodeShiftJis(std::string_view sv)
{
    if (sv.empty()) return {};
#ifdef _WIN32
    const int wlen = MultiByteToWideChar(932, 0, sv.data(), static_cast<int>(sv.size()), nullptr, 0);
    if (wlen > 0) {
        QString out(wlen, Qt::Uninitialized);
        MultiByteToWideChar(932, 0, sv.data(), static_cast<int>(sv.size()),
                            reinterpret_cast<LPWSTR>(out.data()), wlen);
        return out;
    }
#endif
    return QString::fromLatin1(sv.data(), static_cast<int>(sv.size()));
}

class Reader {
public:
    Reader(const uint8_t *data, size_t size, MarshalDoc &doc, QString *err)
        : m_data(data), m_size(size), m_doc(doc), m_err(err)
    {
        // Pre-reserve moderately to reduce reallocations on multi-MB .rvdata2 files
        const size_t estNodes = std::min<size_t>(size / 8 + 16, 1000000);
        m_doc.nodes.reserve(estNodes);
        m_doc.symbols.reserve(256);
        m_doc.blobs.reserve(std::min<size_t>(size / 32 + 16, 250000));
        m_objectTable.reserve(std::min<size_t>(estNodes / 2 + 16, 500000));
    }

    bool parseRoot()
    {
        if (!m_data || m_size < 2) {
            return fail("Ruby Marshal buffer too short");
        }
        if (m_data[0] != 0x04 || m_data[1] != 0x08) {
            return fail(QStringLiteral("Unsupported Ruby Marshal version %1.%2 (expected 4.8)")
                            .arg(int(m_data[0]))
                            .arg(int(m_data[1])));
        }
        m_pos = 2;
        uint32_t root = kInvalidNode;
        if (!parseValue(root, 0)) return false;
        m_doc.rootNode = root;
        return true;
    }

private:
    bool fail(const QString &msg)
    {
        if (m_err && m_err->isEmpty()) *m_err = msg;
        return false;
    }

    size_t remaining() const { return m_pos <= m_size ? (m_size - m_pos) : 0; }

    bool readByte(uint8_t &out)
    {
        if (m_pos >= m_size) return fail("Unexpected EOF in Ruby Marshal stream");
        out = m_data[m_pos++];
        return true;
    }

    bool readFixnum(int64_t &out)
    {
        uint8_t raw = 0;
        if (!readByte(raw)) return false;
        const int8_t c = static_cast<int8_t>(raw);
        if (c == 0) {
            out = 0;
            return true;
        }
        if (c > 4) {
            out = static_cast<int64_t>(c) - 5;
            return true;
        }
        if (c < -4) {
            out = static_cast<int64_t>(c) + 5;
            return true;
        }
        if (c > 0) {
            const int n = c;
            if (remaining() < static_cast<size_t>(n)) return fail("Truncated positive Fixnum");
            uint64_t acc = 0;
            for (int i = 0; i < n; ++i) {
                acc |= static_cast<uint64_t>(m_data[m_pos++]) << (8 * i);
            }
            out = static_cast<int64_t>(acc);
            return true;
        }
        const int n = -c;
        if (remaining() < static_cast<size_t>(n)) return fail("Truncated negative Fixnum");
        uint64_t acc = ~0ULL;
        for (int i = 0; i < n; ++i) {
            acc &= ~(0xFFULL << (8 * i));
            acc |= static_cast<uint64_t>(m_data[m_pos++]) << (8 * i);
        }
        out = static_cast<int64_t>(acc);
        return true;
    }

    bool readLength(size_t &outLen)
    {
        int64_t v = 0;
        if (!readFixnum(v)) return false;
        if (v < 0) return fail("Negative length in Ruby Marshal stream");
        const uint64_t uv = static_cast<uint64_t>(v);
        if (uv > remaining()) return fail("Length exceeds remaining Ruby Marshal buffer");
        outLen = static_cast<size_t>(uv);
        return true;
    }

    bool readBlob(uint32_t &outBlobIdx)
    {
        size_t len = 0;
        if (!readLength(len)) return false;
        if (m_totalBlobBytes + len > kMaxBlobBytes) {
            return fail("Ruby Marshal total string/blob size cap exceeded");
        }
        outBlobIdx = static_cast<uint32_t>(m_doc.blobs.size());
        m_doc.blobs.emplace_back(reinterpret_cast<const char *>(m_data + m_pos), len);
        m_pos += len;
        m_totalBlobBytes += len;
        return true;
    }

    bool readSymbol(uint32_t &outSymId, int depth)
    {
        if (depth > kMaxDepth) {
            return fail("Ruby Marshal maximum nesting depth exceeded in symbol");
        }
        uint8_t tag = 0;
        if (!readByte(tag)) return false;
        if (tag == ':') {
            return readRawSymbolBody(outSymId);
        }
        if (tag == ';') {
            return readSymlinkBody(outSymId);
        }
        if (tag == 'I') {
            uint8_t innerTag = 0;
            if (!readByte(innerTag) || innerTag != ':') {
                return fail("Expected raw symbol ':' after 'I' wrapper in Ruby Marshal stream");
            }
            if (!readRawSymbolBody(outSymId)) return false;
            size_t ivarCount = 0;
            if (!readLength(ivarCount)) return false;
            if (ivarCount > remaining() / 2) return fail("Symbol IVAR count exceeds remaining buffer");
            for (size_t i = 0; i < ivarCount; ++i) {
                uint32_t kSym = kInvalidSymbol;
                uint32_t valNode = kInvalidNode;
                if (!readSymbol(kSym, depth + 1)) return false;
                if (!parseValue(valNode, depth + 1)) return false;
            }
            return true;
        }
        return fail(QStringLiteral("Expected symbol tag ':', ';', or 'I', got 0x%1").arg(tag, 2, 16, QLatin1Char('0')));
    }

    bool readRawSymbolBody(uint32_t &outSymId)
    {
        size_t len = 0;
        if (!readLength(len)) return false;
        if (m_doc.symbols.size() >= kMaxSymbols) return fail("Ruby Marshal symbol table cap exceeded");
        outSymId = static_cast<uint32_t>(m_doc.symbols.size());
        m_doc.symbols.emplace_back(reinterpret_cast<const char *>(m_data + m_pos), len);
        m_pos += len;
        return true;
    }

    bool readSymlinkBody(uint32_t &outSymId)
    {
        int64_t idx = 0;
        if (!readFixnum(idx)) return false;
        if (idx < 0 || static_cast<size_t>(idx) >= m_doc.symbols.size()) {
            return fail("Out-of-bounds symbol link in Ruby Marshal stream");
        }
        outSymId = static_cast<uint32_t>(idx);
        return true;
    }

    bool allocNode(uint32_t &outNode, bool registerObj)
    {
        if (m_doc.nodes.size() >= kMaxNodes) {
            return fail("Ruby Marshal node limit exceeded");
        }
        outNode = static_cast<uint32_t>(m_doc.nodes.size());
        m_doc.nodes.emplace_back();
        if (registerObj) {
            m_objectTable.push_back(outNode);
        }
        return true;
    }

    struct NodeBudgetGuard {
        size_t &reserved;
        size_t amount = 0;
        ~NodeBudgetGuard() { reserved -= amount; }
    };

    bool reserveChildBudget(size_t needNodes, size_t &outGranted)
    {
        outGranted = 0;
        if (needNodes > kMaxNodes
            || m_reservedNodes > kMaxNodes
            || m_doc.nodes.size() > kMaxNodes - m_reservedNodes
            || needNodes > kMaxNodes - m_doc.nodes.size() - m_reservedNodes) {
            return fail("Ruby Marshal cumulative container node budget exceeded");
        }
        m_reservedNodes += needNodes;
        outGranted = needNodes;
        return true;
    }

    bool parseValue(uint32_t &outNode, int depth, bool allowRegisterObj = true)
    {
        if (depth > kMaxDepth) {
            return fail("Ruby Marshal maximum nesting depth exceeded");
        }
        uint8_t tag = 0;
        if (!readByte(tag)) return false;

        switch (tag) {
        case '0': {
            if (!allocNode(outNode, false)) return false;
            m_doc.nodes[outNode].kind = ValueKind::Nil;
            return true;
        }
        case 'T':
        case 'F': {
            if (!allocNode(outNode, false)) return false;
            m_doc.nodes[outNode].kind = ValueKind::Bool;
            m_doc.nodes[outNode].boolVal = (tag == 'T');
            return true;
        }
        case 'i': {
            int64_t v = 0;
            if (!readFixnum(v)) return false;
            if (!allocNode(outNode, false)) return false;
            m_doc.nodes[outNode].kind = ValueKind::Int;
            m_doc.nodes[outNode].intVal = v;
            return true;
        }
        case ':': {
            uint32_t symId = kInvalidSymbol;
            if (!readRawSymbolBody(symId)) return false;
            if (!allocNode(outNode, false)) return false;
            m_doc.nodes[outNode].kind = ValueKind::Symbol;
            m_doc.nodes[outNode].symId = symId;
            return true;
        }
        case ';': {
            uint32_t symId = kInvalidSymbol;
            if (!readSymlinkBody(symId)) return false;
            if (!allocNode(outNode, false)) return false;
            m_doc.nodes[outNode].kind = ValueKind::Symbol;
            m_doc.nodes[outNode].symId = symId;
            return true;
        }
        case '@': {
            int64_t idx = 0;
            if (!readFixnum(idx)) return false;
            if (idx < 0 || static_cast<size_t>(idx) >= m_objectTable.size()) {
                return fail("Out-of-bounds object link '@' in Ruby Marshal stream");
            }
            if (!allocNode(outNode, false)) return false;
            m_doc.nodes[outNode].kind = ValueKind::Link;
            m_doc.nodes[outNode].dataIndex = m_objectTable[static_cast<size_t>(idx)];
            return true;
        }
        case '"': {
            if (!allocNode(outNode, allowRegisterObj)) return false;
            uint32_t blobIdx = 0;
            if (!readBlob(blobIdx)) return false;
            m_doc.nodes[outNode].kind = ValueKind::String;
            m_doc.nodes[outNode].dataIndex = blobIdx;
            return true;
        }
        case '/': {
            if (!allocNode(outNode, allowRegisterObj)) return false;
            uint32_t blobIdx = 0;
            if (!readBlob(blobIdx)) return false;
            uint8_t opts = 0;
            if (!readByte(opts)) return false;
            m_doc.nodes[outNode].kind = ValueKind::String;
            m_doc.nodes[outNode].dataIndex = blobIdx;
            return true;
        }
        case 'f': {
            if (!allocNode(outNode, allowRegisterObj)) return false;
            size_t len = 0;
            if (!readLength(len)) return false;
            std::string_view sv(reinterpret_cast<const char *>(m_data + m_pos), len);
            m_pos += len;
            // Ruby 1.8 floats may include a '\0' followed by binary mantissa bytes; truncate at '\0'.
            const size_t nul = sv.find('\0');
            if (nul != std::string_view::npos) sv = sv.substr(0, nul);
            double val = 0.0;
            if (sv == "inf") {
                val = std::numeric_limits<double>::infinity();
            } else if (sv == "-inf") {
                val = -std::numeric_limits<double>::infinity();
            } else if (sv == "nan") {
                val = std::numeric_limits<double>::quiet_NaN();
            } else {
                std::string tmp(sv);
                val = std::strtod(tmp.c_str(), nullptr);
            }
            m_doc.nodes[outNode].kind = ValueKind::Float;
            m_doc.nodes[outNode].floatVal = val;
            return true;
        }
        case 'l': {
            if (!allocNode(outNode, allowRegisterObj)) return false;
            uint8_t sign = 0;
            if (!readByte(sign)) return false;
            if (sign != '+' && sign != '-') return fail("Invalid Bignum sign byte");
            int64_t words = 0;
            if (!readFixnum(words)) return false;
            if (words < 0) return fail("Negative Bignum length");
            const uint64_t byteCount = static_cast<uint64_t>(words) * 2ULL;
            if (byteCount > remaining()) return fail("Truncated Bignum payload");
            uint64_t mag = 0;
            const size_t copyBytes = std::min<size_t>(static_cast<size_t>(byteCount), 8);
            for (size_t i = 0; i < copyBytes; ++i) {
                mag |= static_cast<uint64_t>(m_data[m_pos + i]) << (8 * i);
            }
            m_pos += static_cast<size_t>(byteCount);
            int64_t signedVal = 0;
            if (sign == '+') {
                signedVal = (mag > static_cast<uint64_t>(std::numeric_limits<int64_t>::max()))
                    ? std::numeric_limits<int64_t>::max()
                    : static_cast<int64_t>(mag);
            } else {
                signedVal = (mag > static_cast<uint64_t>(std::numeric_limits<int64_t>::max()))
                    ? std::numeric_limits<int64_t>::min()
                    : -static_cast<int64_t>(mag);
            }
            m_doc.nodes[outNode].kind = ValueKind::Int;
            m_doc.nodes[outNode].intVal = signedVal;
            return true;
        }
        case '[': {
            if (!allocNode(outNode, allowRegisterObj)) return false;
            size_t count = 0;
            if (!readLength(count)) return false;
            size_t granted = 0;
            if (!reserveChildBudget(count, granted)) return false;
            NodeBudgetGuard guard{m_reservedNodes, granted};
            std::vector<uint32_t> local;
            local.reserve(std::min<size_t>(count, 4096));
            for (size_t i = 0; i < count; ++i) {
                uint32_t elem = kInvalidNode;
                if (!parseValue(elem, depth + 1)) return false;
                local.push_back(elem);
            }
            const uint32_t start = static_cast<uint32_t>(m_doc.arrayItems.size());
            m_doc.arrayItems.insert(m_doc.arrayItems.end(), local.begin(), local.end());
            m_doc.nodes[outNode].kind = ValueKind::Array;
            m_doc.nodes[outNode].dataIndex = start;
            m_doc.nodes[outNode].count = static_cast<uint32_t>(count);
            return true;
        }
        case '{':
        case '}': {
            if (!allocNode(outNode, allowRegisterObj)) return false;
            size_t count = 0;
            if (!readLength(count)) return false;
            if (count > remaining() / 2) return fail("Hash pair count exceeds remaining buffer");
            size_t granted = 0;
            if (!reserveChildBudget(count * 2, granted)) return false;
            NodeBudgetGuard guard{m_reservedNodes, granted};
            std::vector<HashEntry> local;
            local.reserve(std::min<size_t>(count, 4096));
            for (size_t i = 0; i < count; ++i) {
                uint32_t k = kInvalidNode, v = kInvalidNode;
                if (!parseValue(k, depth + 1)) return false;
                if (!parseValue(v, depth + 1)) return false;
                local.push_back(HashEntry{k, v});
            }
            if (tag == '}') {
                uint32_t defVal = kInvalidNode;
                if (!parseValue(defVal, depth + 1)) return false;
            }
            const uint32_t start = static_cast<uint32_t>(m_doc.hashEntries.size());
            m_doc.hashEntries.insert(m_doc.hashEntries.end(), local.begin(), local.end());
            m_doc.nodes[outNode].kind = ValueKind::Hash;
            m_doc.nodes[outNode].dataIndex = start;
            m_doc.nodes[outNode].count = static_cast<uint32_t>(count);
            return true;
        }
        case 'o':
        case 'S': {
            if (!allocNode(outNode, allowRegisterObj)) return false;
            uint32_t classSym = kInvalidSymbol;
            if (!readSymbol(classSym, depth + 1)) return false;
            size_t count = 0;
            if (!readLength(count)) return false;
            if (count > remaining() / 2) return fail("Object ivar count exceeds remaining buffer");
            size_t granted = 0;
            if (!reserveChildBudget(count, granted)) return false;
            NodeBudgetGuard guard{m_reservedNodes, granted};
            std::vector<IvarEntry> local;
            local.reserve(std::min<size_t>(count, 4096));
            for (size_t i = 0; i < count; ++i) {
                uint32_t kSym = kInvalidSymbol;
                uint32_t valNode = kInvalidNode;
                if (!readSymbol(kSym, depth + 1)) return false;
                if (!parseValue(valNode, depth + 1)) return false;
                local.push_back(IvarEntry{kSym, valNode});
            }
            const uint32_t start = static_cast<uint32_t>(m_doc.ivars.size());
            m_doc.ivars.insert(m_doc.ivars.end(), local.begin(), local.end());
            m_doc.nodes[outNode].kind = ValueKind::Object;
            m_doc.nodes[outNode].symId = classSym;
            m_doc.nodes[outNode].dataIndex = start;
            m_doc.nodes[outNode].count = static_cast<uint32_t>(count);
            return true;
        }
        case 'I': {
            // IVAR wrapper: inner object registers once in objectTable, then trailing ivars follow.
            if (!parseValue(outNode, depth + 1, allowRegisterObj)) return false;
            size_t ivarCount = 0;
            if (!readLength(ivarCount)) return false;
            if (ivarCount > remaining() / 2) return fail("IVAR count exceeds remaining buffer");
            StringEncoding detectedEnc = StringEncoding::Unknown;
            for (size_t i = 0; i < ivarCount; ++i) {
                uint32_t kSym = kInvalidSymbol;
                uint32_t valNode = kInvalidNode;
                if (!readSymbol(kSym, depth + 1)) return false;
                if (!parseValue(valNode, depth + 1)) return false;
                const std::string_view kName = m_doc.symbolName(kSym);
                if (kName == "E") {
                    const MarshalValue *v = m_doc.resolve(valNode);
                    if (v && v->kind == ValueKind::Bool) {
                        detectedEnc = v->boolVal ? StringEncoding::Utf8 : StringEncoding::Binary;
                    }
                } else if (kName == "encoding") {
                    const MarshalValue *v = m_doc.resolve(valNode);
                    if (v && v->kind == ValueKind::String) {
                        const std::string_view encStr = m_doc.stringBytes(*v);
                        if (encStr == "UTF-8" || encStr == "utf-8") {
                            detectedEnc = StringEncoding::Utf8;
                        } else if (encStr == "Shift_JIS" || encStr == "Windows-31J" || encStr == "CP932") {
                            detectedEnc = StringEncoding::ShiftJis;
                        }
                    }
                }
            }
            if (detectedEnc != StringEncoding::Unknown && outNode < m_doc.nodes.size()
                && m_doc.nodes[outNode].kind == ValueKind::String) {
                m_doc.nodes[outNode].encoding = detectedEnc;
            }
            return true;
        }
        case 'u': {
            if (!allocNode(outNode, allowRegisterObj)) return false;
            uint32_t classSym = kInvalidSymbol;
            if (!readSymbol(classSym, depth + 1)) return false;
            uint32_t blobIdx = 0;
            if (!readBlob(blobIdx)) return false;
            m_doc.nodes[outNode].kind = ValueKind::UserDefined;
            m_doc.nodes[outNode].symId = classSym;
            m_doc.nodes[outNode].dataIndex = blobIdx;
            return true;
        }
        case 'U': {
            if (!allocNode(outNode, allowRegisterObj)) return false;
            uint32_t classSym = kInvalidSymbol;
            if (!readSymbol(classSym, depth + 1)) return false;
            uint32_t innerNode = kInvalidNode;
            if (!parseValue(innerNode, depth + 1)) return false;
            m_doc.nodes[outNode] = m_doc.nodes[innerNode];
            if (m_doc.nodes[outNode].symId == kInvalidSymbol) {
                m_doc.nodes[outNode].symId = classSym;
            }
            return true;
        }
        case 'C': {
            uint32_t classSym = kInvalidSymbol;
            if (!readSymbol(classSym, depth + 1)) return false;
            if (!parseValue(outNode, depth + 1, allowRegisterObj)) return false;
            if (outNode < m_doc.nodes.size() && m_doc.nodes[outNode].symId == kInvalidSymbol) {
                m_doc.nodes[outNode].symId = classSym;
            }
            return true;
        }
        case 'e': {
            uint32_t modSym = kInvalidSymbol;
            if (!readSymbol(modSym, depth + 1)) return false;
            return parseValue(outNode, depth + 1, allowRegisterObj);
        }
        case 'c':
        case 'm':
        case 'M': {
            if (!allocNode(outNode, allowRegisterObj)) return false;
            uint32_t blobIdx = 0;
            if (!readBlob(blobIdx)) return false;
            m_doc.nodes[outNode].kind = ValueKind::ClassRef;
            m_doc.nodes[outNode].dataIndex = blobIdx;
            return true;
        }
        default:
            return fail(QStringLiteral("Unsupported Ruby Marshal type tag 0x%1 at offset %2")
                            .arg(tag, 2, 16, QLatin1Char('0'))
                            .arg(m_pos - 1));
        }
    }

    const uint8_t *m_data = nullptr;
    size_t m_size = 0;
    size_t m_pos = 0;
    size_t m_totalBlobBytes = 0;
    size_t m_reservedNodes = 0;
    MarshalDoc &m_doc;
    QString *m_err = nullptr;
    std::vector<uint32_t> m_objectTable;
};

} // namespace

bool MarshalDoc::parse(const uint8_t *data, size_t size, MarshalDoc &out, QString *errorOut)
{
    out = MarshalDoc{};
    Reader reader(data, size, out, errorOut);
    return reader.parseRoot();
}

const MarshalValue *MarshalDoc::resolve(uint32_t nodeIdx) const
{
    uint32_t cur = nodeIdx;
    for (int hops = 0; hops < 8; ++hops) {
        if (cur >= nodes.size()) return nullptr;
        const MarshalValue &v = nodes[cur];
        if (v.kind != ValueKind::Link) return &v;
        if (v.dataIndex == cur) return nullptr; // self-link cycle guard
        cur = v.dataIndex;
    }
    return nullptr;
}

uint32_t MarshalDoc::findSymbolId(std::string_view name) const
{
    for (size_t i = 0; i < symbols.size(); ++i) {
        if (symbols[i] == name) return static_cast<uint32_t>(i);
    }
    return kInvalidSymbol;
}

std::string_view MarshalDoc::symbolName(uint32_t symId) const
{
    if (symId >= symbols.size()) return {};
    return symbols[symId];
}

std::string_view MarshalDoc::stringBytes(const MarshalValue &v) const
{
    if ((v.kind != ValueKind::String && v.kind != ValueKind::UserDefined && v.kind != ValueKind::ClassRef)
        || v.dataIndex >= blobs.size()) {
        return {};
    }
    return blobs[v.dataIndex];
}

QString MarshalDoc::decodeString(const MarshalValue &v) const
{
    if (v.kind == ValueKind::Symbol) {
        const auto sv = symbolName(v.symId);
        return QString::fromUtf8(sv.data(), static_cast<int>(sv.size()));
    }
    if (v.kind != ValueKind::String) return {};
    const auto sv = stringBytes(v);
    if (sv.empty()) return {};
    if (v.encoding == StringEncoding::Utf8) {
        return QString::fromUtf8(sv.data(), static_cast<int>(sv.size()));
    }
    if (v.encoding == StringEncoding::ShiftJis) {
        return decodeShiftJis(sv);
    }
    if (isValidUtf8(sv)) {
        return QString::fromUtf8(sv.data(), static_cast<int>(sv.size()));
    }
    return decodeShiftJis(sv);
}

std::string_view MarshalDoc::objectClassName(const MarshalValue &v) const
{
    return symbolName(v.symId);
}

uint32_t MarshalDoc::objectIvarNode(const MarshalValue &obj, uint32_t symId) const
{
    if (obj.kind != ValueKind::Object || symId == kInvalidSymbol) return kInvalidNode;
    const size_t begin = obj.dataIndex;
    const size_t end = begin + obj.count;
    if (end > ivars.size()) return kInvalidNode;
    for (size_t i = begin; i < end; ++i) {
        if (ivars[i].symId == symId) return ivars[i].valueNode;
    }
    return kInvalidNode;
}

uint32_t MarshalDoc::objectIvarNode(const MarshalValue &obj, std::string_view ivarName) const
{
    const uint32_t symId = findSymbolId(ivarName);
    return objectIvarNode(obj, symId);
}

const MarshalValue *MarshalDoc::objectIvar(const MarshalValue &obj, uint32_t symId) const
{
    return resolve(objectIvarNode(obj, symId));
}

const MarshalValue *MarshalDoc::objectIvar(const MarshalValue &obj, std::string_view ivarName) const
{
    return resolve(objectIvarNode(obj, ivarName));
}

} // namespace parsers::ruby
