// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "detail/RubyMarshalInternal.h"

#include <cmath>
#include <cstdio>
#include <unordered_map>
#include <unordered_set>

namespace parsers::ruby {
using detail::kMaxDepth;
using detail::kMaxSerializedBytes;

namespace {

class Writer {
public:
    Writer(const MarshalDoc &doc, std::vector<uint8_t> &out, QString *err)
        : m_doc(doc), m_out(out), m_err(err), m_emittedSymId(doc.symbols.size(), kInvalidSymbol)
    {
        m_out.clear();
        m_out.reserve(std::min<size_t>(doc.nodes.size() * 8 + 64, 4u * 1024u * 1024u));
        m_emittedObjId.reserve(std::min<size_t>(doc.nodes.size() / 2 + 16, 500000));
    }

    bool writeRoot()
    {
        if (m_doc.rootNode >= m_doc.nodes.size()) {
            return fail("Ruby Marshal document has invalid root node");
        }
        m_out.push_back(0x04);
        m_out.push_back(0x08);
        return writeNode(m_doc.rootNode, 0);
    }

private:
    bool fail(const QString &msg)
    {
        if (m_err && m_err->isEmpty()) *m_err = msg;
        return false;
    }

    bool checkCap(size_t addBytes)
    {
        if (addBytes > kMaxSerializedBytes || m_out.size() > kMaxSerializedBytes - addBytes) {
            return fail("Ruby Marshal serialized output size cap exceeded");
        }
        return true;
    }

    bool writeByte(uint8_t b)
    {
        if (!checkCap(1)) return false;
        m_out.push_back(b);
        return true;
    }

    bool writeBytes(const char *data, size_t len)
    {
        if (!checkCap(len)) return false;
        if (len > 0) {
            const auto *p = reinterpret_cast<const uint8_t *>(data);
            m_out.insert(m_out.end(), p, p + len);
        }
        return true;
    }

    bool writeFixnum(int64_t v)
    {
        if (v < -2147483648LL || v > 2147483647LL) {
            return fail("Ruby Marshal Fixnum out of 32-bit signed range");
        }
        if (v == 0) {
            return writeByte(0);
        }
        if (v > 0 && v <= 122) {
            return writeByte(static_cast<uint8_t>(v + 5));
        }
        if (v < 0 && v >= -123) {
            return writeByte(static_cast<uint8_t>(static_cast<int8_t>(v - 5)));
        }
        if (v > 0) {
            int n = 1;
            if (v > 0xFFFFFFLL) n = 4;
            else if (v > 0xFFFFLL) n = 3;
            else if (v > 0xFFLL) n = 2;
            if (!writeByte(static_cast<uint8_t>(n))) return false;
            const uint64_t uv = static_cast<uint64_t>(v);
            for (int i = 0; i < n; ++i) {
                if (!writeByte(static_cast<uint8_t>((uv >> (8 * i)) & 0xFFu))) return false;
            }
            return true;
        }
        int n = 1;
        if (v < -0x1000000LL) n = 4;
        else if (v < -0x10000LL) n = 3;
        else if (v < -0x100LL) n = 2;
        if (!writeByte(static_cast<uint8_t>(static_cast<int8_t>(-n)))) return false;
        const uint64_t uv = static_cast<uint64_t>(v);
        for (int i = 0; i < n; ++i) {
            if (!writeByte(static_cast<uint8_t>((uv >> (8 * i)) & 0xFFu))) return false;
        }
        return true;
    }

    bool writeBlob(uint32_t blobIdx)
    {
        if (blobIdx >= m_doc.blobs.size()) return fail("Out-of-bounds blob index during serialize");
        const std::string &s = m_doc.blobs[blobIdx];
        if (!writeFixnum(static_cast<int64_t>(s.size()))) return false;
        return writeBytes(s.data(), s.size());
    }

    bool writeSymbol(uint32_t symId, int depth)
    {
        if (depth > kMaxDepth) return fail("Ruby Marshal maximum nesting depth exceeded while writing symbol");
        if (symId >= m_doc.symbols.size()) return fail("Out-of-bounds symbol ID during serialize");
        if (m_emittedSymId[symId] != kInvalidSymbol) {
            if (!writeByte(';')) return false;
            return writeFixnum(static_cast<int64_t>(m_emittedSymId[symId]));
        }
        m_emittedSymId[symId] = m_nextSymId++;
        const bool hasMeta = (symId < m_doc.symbolMeta.size() && m_doc.symbolMeta[symId].hasIvar);
        if (hasMeta && !writeByte('I')) return false;
        if (!writeByte(':')) return false;
        const std::string &name = m_doc.symbols[symId];
        if (!writeFixnum(static_cast<int64_t>(name.size()))) return false;
        if (!writeBytes(name.data(), name.size())) return false;
        if (hasMeta) {
            const SymbolMeta &meta = m_doc.symbolMeta[symId];
            if (static_cast<size_t>(meta.extraIvarStart) + meta.extraIvarCount > m_doc.ivars.size()) {
                return fail("Out-of-bounds symbol IVAR range during serialize");
            }
            if (!writeFixnum(static_cast<int64_t>(meta.extraIvarCount))) return false;
            for (uint32_t i = 0; i < meta.extraIvarCount; ++i) {
                const IvarEntry &iv = m_doc.ivars[meta.extraIvarStart + i];
                if (!writeSymbol(iv.symId, depth + 1)) return false;
                if (!writeNode(iv.valueNode, depth + 1)) return false;
            }
        }
        return true;
    }

    bool writeNode(uint32_t nodeIdx, int depth)
    {
        if (depth > kMaxDepth) return fail("Ruby Marshal maximum nesting depth exceeded during serialize");
        if (nodeIdx >= m_doc.nodes.size()) return fail("Out-of-bounds node index during serialize");

        const MarshalValue &v = m_doc.nodes[nodeIdx];

        if (v.kind == ValueKind::Link) {
            uint32_t target = v.dataIndex;
            for (int hops = 0; hops < 8 && target < m_doc.nodes.size() && m_doc.nodes[target].kind == ValueKind::Link; ++hops) {
                if (m_doc.nodes[target].dataIndex == target) return fail("Self-referential link during serialize");
                target = m_doc.nodes[target].dataIndex;
            }
            const auto it = m_emittedObjId.find(target);
            if (it != m_emittedObjId.end()) {
                if (!writeByte('@')) return false;
                return writeFixnum(static_cast<int64_t>(it->second));
            }
            // If an earlier mutation (e.g. setStringValue dropping :encoding) orphaned the first occurrence
            // of a shared object, emit target inline at its new first-use site while guarding against cycles.
            if (target < m_doc.nodes.size()
                && m_doc.nodes[target].registersObject
                && m_activeNodes.find(target) == m_activeNodes.end()) {
                return writeNode(target, depth + 1);
            }
            return fail("Object link '@' references unemitted or cyclic target node");
        }

        struct ActiveNodeGuard {
            std::unordered_set<uint32_t> *set = nullptr;
            uint32_t id = kInvalidNode;
            ~ActiveNodeGuard()
            {
                if (set && id != kInvalidNode) set->erase(id);
            }
        } activeGuard;

        if (v.registersObject) {
            const auto it = m_emittedObjId.find(nodeIdx);
            if (it != m_emittedObjId.end()) {
                if (!writeByte('@')) return false;
                return writeFixnum(static_cast<int64_t>(it->second));
            }
            m_emittedObjId.emplace(nodeIdx, m_nextObjId++);
            m_activeNodes.insert(nodeIdx);
            activeGuard.set = &m_activeNodes;
            activeGuard.id = nodeIdx;
        }

        if (v.hasIvarWrapper) {
            if (!writeByte('I')) return false;
        }

        if (v.wrapperCount > 0) {
            if (static_cast<size_t>(v.wrapperStart) + v.wrapperCount > m_doc.wrappers.size()) {
                return fail("Out-of-bounds wrapper range during serialize");
            }
            for (uint32_t i = 0; i < v.wrapperCount; ++i) {
                const WrapperEntry &w = m_doc.wrappers[v.wrapperStart + i];
                if (!writeByte(w.tag)) return false;
                if (!writeSymbol(w.symId, depth + 1)) return false;
            }
        }

        const uint8_t tag = v.rawTag;
        if (tag == 'U') {
            if (!writeByte('U')) return false;
            if (!writeSymbol(v.userMarshalClassSym, depth + 1)) return false;
            if (!writeNode(v.userMarshalInnerNode, depth + 1)) return false;
        } else {
            switch (v.kind) {
            case ValueKind::Nil:
                if (!writeByte('0')) return false;
                break;
            case ValueKind::Bool:
                if (!writeByte(v.boolVal ? 'T' : 'F')) return false;
                break;
            case ValueKind::Int:
                if (tag == 'l') {
                    if (v.rawBlobIndex >= m_doc.blobs.size()) return fail("Missing raw blob for Bignum");
                    const std::string &raw = m_doc.blobs[v.rawBlobIndex];
                    if ((raw.size() & 1u) != 0) return fail("Invalid Bignum raw byte length");
                    if (!writeByte('l')) return false;
                    if (!writeByte(v.bignumSign == '-' ? '-' : '+')) return false;
                    if (!writeFixnum(static_cast<int64_t>(raw.size() / 2))) return false;
                    if (!writeBytes(raw.data(), raw.size())) return false;
                } else {
                    if (!writeByte('i')) return false;
                    if (!writeFixnum(v.intVal)) return false;
                }
                break;
            case ValueKind::Float:
                if (!writeByte('f')) return false;
                if (v.rawBlobIndex < m_doc.blobs.size()) {
                    if (!writeBlob(v.rawBlobIndex)) return false;
                } else {
                    char buf[64] = {};
                    if (std::isnan(v.floatVal)) {
                        std::strcpy(buf, "nan");
                    } else if (std::isinf(v.floatVal)) {
                        std::strcpy(buf, v.floatVal < 0 ? "-inf" : "inf");
                    } else {
                        std::snprintf(buf, sizeof(buf), "%.17g", v.floatVal);
                    }
                    const size_t n = std::strlen(buf);
                    if (!writeFixnum(static_cast<int64_t>(n))) return false;
                    if (!writeBytes(buf, n)) return false;
                }
                break;
            case ValueKind::Symbol:
                if (!writeSymbol(v.symId, depth)) return false;
                break;
            case ValueKind::String:
                if (tag == '/') {
                    if (!writeByte('/')) return false;
                    if (!writeBlob(v.dataIndex)) return false;
                    if (!writeByte(v.regexpOpts)) return false;
                } else {
                    if (!writeByte('"')) return false;
                    if (!writeBlob(v.dataIndex)) return false;
                }
                break;
            case ValueKind::Array: {
                if (static_cast<size_t>(v.dataIndex) + v.count > m_doc.arrayItems.size()) {
                    return fail("Out-of-bounds array range during serialize");
                }
                if (!writeByte('[')) return false;
                if (!writeFixnum(static_cast<int64_t>(v.count))) return false;
                for (uint32_t i = 0; i < v.count; ++i) {
                    if (!writeNode(m_doc.arrayItems[v.dataIndex + i], depth + 1)) return false;
                }
                break;
            }
            case ValueKind::Hash: {
                if (static_cast<size_t>(v.dataIndex) + v.count > m_doc.hashEntries.size()) {
                    return fail("Out-of-bounds hash range during serialize");
                }
                const uint8_t htag = (tag == '}') ? '}' : '{';
                if (!writeByte(htag)) return false;
                if (!writeFixnum(static_cast<int64_t>(v.count))) return false;
                for (uint32_t i = 0; i < v.count; ++i) {
                    const HashEntry &e = m_doc.hashEntries[v.dataIndex + i];
                    if (!writeNode(e.keyNode, depth + 1)) return false;
                    if (!writeNode(e.valueNode, depth + 1)) return false;
                }
                if (htag == '}') {
                    if (!writeNode(v.defaultValueNode, depth + 1)) return false;
                }
                break;
            }
            case ValueKind::Object: {
                if (static_cast<size_t>(v.dataIndex) + v.count > m_doc.ivars.size()) {
                    return fail("Out-of-bounds object ivar range during serialize");
                }
                const uint8_t otag = (tag == 'S') ? 'S' : 'o';
                if (!writeByte(otag)) return false;
                if (!writeSymbol(v.symId, depth + 1)) return false;
                if (!writeFixnum(static_cast<int64_t>(v.count))) return false;
                for (uint32_t i = 0; i < v.count; ++i) {
                    const IvarEntry &iv = m_doc.ivars[v.dataIndex + i];
                    if (!writeSymbol(iv.symId, depth + 1)) return false;
                    if (!writeNode(iv.valueNode, depth + 1)) return false;
                }
                break;
            }
            case ValueKind::UserDefined:
                if (!writeByte('u')) return false;
                if (!writeSymbol(v.symId, depth + 1)) return false;
                if (!writeBlob(v.dataIndex)) return false;
                break;
            case ValueKind::ClassRef: {
                const uint8_t ctag = (tag == 'm' || tag == 'M') ? tag : 'c';
                if (!writeByte(ctag)) return false;
                if (!writeBlob(v.dataIndex)) return false;
                break;
            }
            case ValueKind::Link:
                break;
            }
        }

        if (v.hasIvarWrapper) {
            if (static_cast<size_t>(v.extraIvarStart) + v.extraIvarCount > m_doc.ivars.size()) {
                return fail("Out-of-bounds extra IVAR range during serialize");
            }
            if (!writeFixnum(static_cast<int64_t>(v.extraIvarCount))) return false;
            for (uint32_t i = 0; i < v.extraIvarCount; ++i) {
                const IvarEntry &iv = m_doc.ivars[v.extraIvarStart + i];
                if (!writeSymbol(iv.symId, depth + 1)) return false;
                if (!writeNode(iv.valueNode, depth + 1)) return false;
            }
        }

        return true;
    }

    const MarshalDoc &m_doc;
    std::vector<uint8_t> &m_out;
    QString *m_err = nullptr;
    std::vector<uint32_t> m_emittedSymId;
    uint32_t m_nextSymId = 0;
    std::unordered_map<uint32_t, uint32_t> m_emittedObjId;
    std::unordered_set<uint32_t> m_activeNodes;
    uint32_t m_nextObjId = 0;
};

} // namespace

bool MarshalDoc::setStringValue(uint32_t nodeIdx, const QString &utf8Text, bool emitRuby19Utf8Ivar)
{
    uint32_t cur = nodeIdx;
    for (int hops = 0; hops < 8; ++hops) {
        if (cur >= nodes.size()) return false;
        if (nodes[cur].kind != ValueKind::Link) break;
        if (nodes[cur].dataIndex == cur) return false;
        cur = nodes[cur].dataIndex;
    }
    if (cur >= nodes.size()) return false;
    if (nodes[cur].kind != ValueKind::String || nodes[cur].rawTag != '"') {
        return false;
    }

    const QByteArray utf8 = utf8Text.toUtf8();
    const uint32_t newBlobIdx = static_cast<uint32_t>(blobs.size());
    blobs.emplace_back(utf8.constData(), static_cast<size_t>(utf8.size()));

    // Collect any non-encoding extra ivars already present on this string
    std::vector<IvarEntry> preservedIvars;
    {
        const MarshalValue &oldNode = nodes[cur];
        if (oldNode.hasIvarWrapper
            && static_cast<size_t>(oldNode.extraIvarStart) + oldNode.extraIvarCount <= ivars.size()) {
            for (uint32_t i = 0; i < oldNode.extraIvarCount; ++i) {
                const IvarEntry &iv = ivars[oldNode.extraIvarStart + i];
                const std::string_view kName = symbolName(iv.symId);
                if (kName == "E" || kName == "encoding") continue;
                preservedIvars.push_back(iv);
            }
        }
    }

    if (emitRuby19Utf8Ivar) {
        uint32_t symE = findSymbolId("E");
        if (symE == kInvalidSymbol) {
            symE = static_cast<uint32_t>(symbols.size());
            symbols.emplace_back("E");
            if (symbolMeta.size() < symbols.size()) symbolMeta.resize(symbols.size());
        }
        const uint32_t trueNodeIdx = static_cast<uint32_t>(nodes.size());
        MarshalValue trueVal;
        trueVal.kind = ValueKind::Bool;
        trueVal.rawTag = 'T';
        trueVal.boolVal = true;
        trueVal.registersObject = false;
        nodes.push_back(trueVal);

        const uint32_t start = static_cast<uint32_t>(ivars.size());
        ivars.push_back(IvarEntry{symE, trueNodeIdx});
        for (const auto &iv : preservedIvars) ivars.push_back(iv);

        MarshalValue &node = nodes[cur];
        node.dataIndex = newBlobIdx;
        node.rawTag = '"';
        node.encoding = StringEncoding::Utf8;
        node.hasIvarWrapper = true;
        node.extraIvarStart = start;
        node.extraIvarCount = static_cast<uint32_t>(1 + preservedIvars.size());
    } else {
        MarshalValue &node = nodes[cur];
        node.dataIndex = newBlobIdx;
        node.rawTag = '"';
        node.encoding = StringEncoding::Unknown;
        if (preservedIvars.empty()) {
            node.hasIvarWrapper = false;
            node.extraIvarStart = 0;
            node.extraIvarCount = 0;
        } else {
            const uint32_t start = static_cast<uint32_t>(ivars.size());
            for (const auto &iv : preservedIvars) ivars.push_back(iv);
            node.hasIvarWrapper = true;
            node.extraIvarStart = start;
            node.extraIvarCount = static_cast<uint32_t>(preservedIvars.size());
        }
    }
    return true;
}

bool MarshalDoc::serialize(std::vector<uint8_t> &outBytes, QString *errorOut) const
{
    Writer writer(*this, outBytes, errorOut);
    return writer.writeRoot();
}

} // namespace parsers::ruby
