// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "detail/RubyMarshalInternal.h"

#include <cmath>
#include <cstdlib>

namespace parsers::ruby {
using detail::decodeShiftJis;
using detail::isValidUtf8;
using detail::kMaxBlobBytes;
using detail::kMaxDepth;
using detail::kMaxNodes;
using detail::kMaxSymbols;

namespace {

class Reader {
public:
    Reader(const uint8_t *data, size_t size, MarshalDoc &doc, QString *err)
        : m_data(data), m_size(size), m_doc(doc), m_err(err)
    {
        const size_t estNodes = std::min<size_t>(size / 8 + 16, 1000000);
        m_doc.nodes.reserve(estNodes);
        m_doc.symbols.reserve(256);
        m_doc.symbolMeta.reserve(256);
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

    bool readBlobOfLen(size_t len, uint32_t &outBlobIdx)
    {
        if (len > remaining()) return fail("Blob length exceeds remaining Ruby Marshal buffer");
        if (m_totalBlobBytes + len > kMaxBlobBytes) {
            return fail("Ruby Marshal total string/blob size cap exceeded");
        }
        outBlobIdx = static_cast<uint32_t>(m_doc.blobs.size());
        m_doc.blobs.emplace_back(reinterpret_cast<const char *>(m_data + m_pos), len);
        m_pos += len;
        m_totalBlobBytes += len;
        return true;
    }

    bool readBlob(uint32_t &outBlobIdx)
    {
        size_t len = 0;
        if (!readLength(len)) return false;
        return readBlobOfLen(len, outBlobIdx);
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
            std::vector<IvarEntry> local;
            local.reserve(std::min<size_t>(ivarCount, 16));
            for (size_t i = 0; i < ivarCount; ++i) {
                uint32_t kSym = kInvalidSymbol;
                uint32_t valNode = kInvalidNode;
                if (!readSymbol(kSym, depth + 1)) return false;
                if (!parseValue(valNode, depth + 1)) return false;
                local.push_back(IvarEntry{kSym, valNode});
            }
            const uint32_t start = static_cast<uint32_t>(m_doc.ivars.size());
            m_doc.ivars.insert(m_doc.ivars.end(), local.begin(), local.end());
            m_doc.symbolMeta[outSymId] = SymbolMeta{true, start, static_cast<uint32_t>(local.size())};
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
        m_doc.symbolMeta.emplace_back();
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
        m_doc.nodes[outNode].registersObject = registerObj;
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
            auto &n = m_doc.nodes[outNode];
            n.kind = ValueKind::Nil;
            n.rawTag = '0';
            return true;
        }
        case 'T':
        case 'F': {
            if (!allocNode(outNode, false)) return false;
            auto &n = m_doc.nodes[outNode];
            n.kind = ValueKind::Bool;
            n.rawTag = tag;
            n.boolVal = (tag == 'T');
            return true;
        }
        case 'i': {
            int64_t v = 0;
            if (!readFixnum(v)) return false;
            if (!allocNode(outNode, false)) return false;
            auto &n = m_doc.nodes[outNode];
            n.kind = ValueKind::Int;
            n.rawTag = 'i';
            n.intVal = v;
            return true;
        }
        case ':': {
            uint32_t symId = kInvalidSymbol;
            if (!readRawSymbolBody(symId)) return false;
            if (!allocNode(outNode, false)) return false;
            auto &n = m_doc.nodes[outNode];
            n.kind = ValueKind::Symbol;
            n.rawTag = ':';
            n.symId = symId;
            return true;
        }
        case ';': {
            uint32_t symId = kInvalidSymbol;
            if (!readSymlinkBody(symId)) return false;
            if (!allocNode(outNode, false)) return false;
            auto &n = m_doc.nodes[outNode];
            n.kind = ValueKind::Symbol;
            n.rawTag = ';';
            n.symId = symId;
            return true;
        }
        case '@': {
            int64_t idx = 0;
            if (!readFixnum(idx)) return false;
            if (idx < 0 || static_cast<size_t>(idx) >= m_objectTable.size()) {
                return fail("Out-of-bounds object link '@' in Ruby Marshal stream");
            }
            if (!allocNode(outNode, false)) return false;
            auto &n = m_doc.nodes[outNode];
            n.kind = ValueKind::Link;
            n.rawTag = '@';
            n.dataIndex = m_objectTable[static_cast<size_t>(idx)];
            return true;
        }
        case '"': {
            if (!allocNode(outNode, allowRegisterObj)) return false;
            uint32_t blobIdx = 0;
            if (!readBlob(blobIdx)) return false;
            auto &n = m_doc.nodes[outNode];
            n.kind = ValueKind::String;
            n.rawTag = '"';
            n.dataIndex = blobIdx;
            return true;
        }
        case '/': {
            if (!allocNode(outNode, allowRegisterObj)) return false;
            uint32_t blobIdx = 0;
            if (!readBlob(blobIdx)) return false;
            uint8_t opts = 0;
            if (!readByte(opts)) return false;
            auto &n = m_doc.nodes[outNode];
            n.kind = ValueKind::String;
            n.rawTag = '/';
            n.regexpOpts = opts;
            n.dataIndex = blobIdx;
            return true;
        }
        case 'f': {
            if (!allocNode(outNode, allowRegisterObj)) return false;
            uint32_t rawBlobIdx = 0;
            if (!readBlob(rawBlobIdx)) return false;
            std::string_view sv = m_doc.blobs[rawBlobIdx];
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
            auto &n = m_doc.nodes[outNode];
            n.kind = ValueKind::Float;
            n.rawTag = 'f';
            n.floatVal = val;
            n.rawBlobIndex = rawBlobIdx;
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
            uint32_t rawBlobIdx = 0;
            if (!readBlobOfLen(static_cast<size_t>(byteCount), rawBlobIdx)) return false;
            const std::string &raw = m_doc.blobs[rawBlobIdx];
            uint64_t mag = 0;
            const size_t copyBytes = std::min<size_t>(raw.size(), 8);
            for (size_t i = 0; i < copyBytes; ++i) {
                mag |= static_cast<uint64_t>(static_cast<uint8_t>(raw[i])) << (8 * i);
            }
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
            auto &n = m_doc.nodes[outNode];
            n.kind = ValueKind::Int;
            n.rawTag = 'l';
            n.bignumSign = sign;
            n.intVal = signedVal;
            n.rawBlobIndex = rawBlobIdx;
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
            auto &n = m_doc.nodes[outNode];
            n.kind = ValueKind::Array;
            n.rawTag = '[';
            n.dataIndex = start;
            n.count = static_cast<uint32_t>(count);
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
            uint32_t defVal = kInvalidNode;
            if (tag == '}') {
                if (!parseValue(defVal, depth + 1)) return false;
            }
            const uint32_t start = static_cast<uint32_t>(m_doc.hashEntries.size());
            m_doc.hashEntries.insert(m_doc.hashEntries.end(), local.begin(), local.end());
            auto &n = m_doc.nodes[outNode];
            n.kind = ValueKind::Hash;
            n.rawTag = tag;
            n.dataIndex = start;
            n.count = static_cast<uint32_t>(count);
            n.defaultValueNode = defVal;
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
            auto &n = m_doc.nodes[outNode];
            n.kind = ValueKind::Object;
            n.rawTag = tag;
            n.symId = classSym;
            n.dataIndex = start;
            n.count = static_cast<uint32_t>(count);
            return true;
        }
        case 'I': {
            // IVAR wrapper: inner object registers once in objectTable, then trailing ivars follow.
            if (!parseValue(outNode, depth + 1, allowRegisterObj)) return false;
            size_t ivarCount = 0;
            if (!readLength(ivarCount)) return false;
            if (ivarCount > remaining() / 2) return fail("IVAR count exceeds remaining buffer");
            StringEncoding detectedEnc = StringEncoding::Unknown;
            std::vector<IvarEntry> local;
            local.reserve(std::min<size_t>(ivarCount, 16));
            for (size_t i = 0; i < ivarCount; ++i) {
                uint32_t kSym = kInvalidSymbol;
                uint32_t valNode = kInvalidNode;
                if (!readSymbol(kSym, depth + 1)) return false;
                if (!parseValue(valNode, depth + 1)) return false;
                local.push_back(IvarEntry{kSym, valNode});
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
            const uint32_t start = static_cast<uint32_t>(m_doc.ivars.size());
            m_doc.ivars.insert(m_doc.ivars.end(), local.begin(), local.end());
            if (outNode < m_doc.nodes.size()) {
                auto &n = m_doc.nodes[outNode];
                n.hasIvarWrapper = true;
                n.extraIvarStart = start;
                n.extraIvarCount = static_cast<uint32_t>(local.size());
                if (detectedEnc != StringEncoding::Unknown && n.kind == ValueKind::String) {
                    n.encoding = detectedEnc;
                }
            }
            return true;
        }
        case 'u': {
            if (!allocNode(outNode, allowRegisterObj)) return false;
            uint32_t classSym = kInvalidSymbol;
            if (!readSymbol(classSym, depth + 1)) return false;
            uint32_t blobIdx = 0;
            if (!readBlob(blobIdx)) return false;
            auto &n = m_doc.nodes[outNode];
            n.kind = ValueKind::UserDefined;
            n.rawTag = 'u';
            n.symId = classSym;
            n.dataIndex = blobIdx;
            return true;
        }
        case 'U': {
            if (!allocNode(outNode, allowRegisterObj)) return false;
            uint32_t classSym = kInvalidSymbol;
            if (!readSymbol(classSym, depth + 1)) return false;
            uint32_t innerNode = kInvalidNode;
            if (!parseValue(innerNode, depth + 1)) return false;
            // Preserve read compatibility by copying observable fields, while keeping exact 'U' serialization metadata.
            const MarshalValue innerCopy = m_doc.nodes[innerNode];
            auto &n = m_doc.nodes[outNode];
            n.kind = innerCopy.kind;
            n.boolVal = innerCopy.boolVal;
            n.encoding = innerCopy.encoding;
            n.intVal = innerCopy.intVal;
            n.floatVal = innerCopy.floatVal;
            n.symId = (innerCopy.symId != kInvalidSymbol) ? innerCopy.symId : classSym;
            n.dataIndex = innerCopy.dataIndex;
            n.count = innerCopy.count;
            n.rawTag = 'U';
            n.registersObject = allowRegisterObj;
            n.userMarshalClassSym = classSym;
            n.userMarshalInnerNode = innerNode;
            return true;
        }
        case 'C':
        case 'e': {
            std::vector<WrapperEntry> wraps;
            uint8_t curTag = tag;
            while (curTag == 'C' || curTag == 'e') {
                uint32_t sym = kInvalidSymbol;
                if (!readSymbol(sym, depth + 1)) return false;
                wraps.push_back(WrapperEntry{curTag, sym});
                if (m_pos >= m_size) return fail("Unexpected EOF after Ruby Marshal wrapper tag");
                if (m_data[m_pos] == 'C' || m_data[m_pos] == 'e') {
                    curTag = m_data[m_pos++];
                } else {
                    break;
                }
            }
            if (!parseValue(outNode, depth + 1, allowRegisterObj)) return false;
            const uint32_t start = static_cast<uint32_t>(m_doc.wrappers.size());
            m_doc.wrappers.insert(m_doc.wrappers.end(), wraps.begin(), wraps.end());
            if (outNode < m_doc.nodes.size()) {
                auto &n = m_doc.nodes[outNode];
                n.wrapperStart = start;
                n.wrapperCount = static_cast<uint32_t>(wraps.size());
                for (const auto &w : wraps) {
                    if (w.tag == 'C' && n.symId == kInvalidSymbol) {
                        n.symId = w.symId;
                        break;
                    }
                }
            }
            return true;
        }
        case 'c':
        case 'm':
        case 'M': {
            if (!allocNode(outNode, allowRegisterObj)) return false;
            uint32_t blobIdx = 0;
            if (!readBlob(blobIdx)) return false;
            auto &n = m_doc.nodes[outNode];
            n.kind = ValueKind::ClassRef;
            n.rawTag = tag;
            n.dataIndex = blobIdx;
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
        if (v.dataIndex == cur) return nullptr;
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
