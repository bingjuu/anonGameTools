#include "detail/MemoryCheatEngineInternal.h"

namespace memory_cheat_detail {

int naturalAlignment(ValueType type)
{
    switch (type) {
    case ValueType::I8:
    case ValueType::U8:
    case ValueType::Utf8: return 1;
    case ValueType::I16:
    case ValueType::U16:
    case ValueType::Utf16: return 2;
    case ValueType::I32:
    case ValueType::U32:
    case ValueType::F32:
    case ValueType::V8Smi:
    case ValueType::RubyFixnum: return 4;
    case ValueType::I64:
    case ValueType::U64:
    case ValueType::F64: return 8;
    }
    return 4;
}

bool isStringType(ValueType type)
{
    return type == ValueType::Utf8 || type == ValueType::Utf16;
}

bool isFloatType(ValueType type)
{
    return type == ValueType::F32 || type == ValueType::F64;
}

bool parseDoubleFlexible(const QJsonValue &val, double *out, bool *isIntegerLooking)
{
    if (!out) return false;
    if (val.isDouble()) {
        const double d = val.toDouble();
        if (!std::isfinite(d)) return false;
        *out = d;
        if (isIntegerLooking) *isIntegerLooking = (std::floor(d) == d);
        return true;
    }
    if (val.isString()) {
        const QString s = val.toString().trimmed();
        if (s.isEmpty()) return false;
        bool ok = false;
        if (s.startsWith(QStringLiteral("0x"), Qt::CaseInsensitive)) {
            const quint64 u = s.mid(2).toULongLong(&ok, 16);
            if (!ok) return false;
            *out = double(u);
            if (isIntegerLooking) *isIntegerLooking = true;
            return true;
        }
        const double d = s.toDouble(&ok);
        if (!ok || !std::isfinite(d)) return false;
        *out = d;
        if (isIntegerLooking) *isIntegerLooking = !s.contains(QLatin1Char('.')) && !s.contains(QLatin1Char('e'), Qt::CaseInsensitive) && (std::floor(d) == d);
        return true;
    }
    return false;
}

bool parseSigned64Flexible(const QJsonValue &val, qint64 *out)
{
    if (!out) return false;
    if (val.isDouble()) {
        const double d = val.toDouble();
        if (!std::isfinite(d) || std::floor(d) != d) return false;
        if (d < double(std::numeric_limits<qint64>::min()) || d > 9223372036854774784.0) return false;
        *out = val.toVariant().toLongLong();
        return true;
    }
    if (val.isString()) {
        const QString s = val.toString().trimmed();
        if (s.isEmpty()) return false;
        bool ok = false;
        if (s.startsWith(QStringLiteral("0x"), Qt::CaseInsensitive)) {
            const quint64 u = s.mid(2).toULongLong(&ok, 16);
            if (!ok) return false;
            *out = static_cast<qint64>(u);
            return true;
        }
        const qint64 v = s.toLongLong(&ok, 10);
        if (ok) {
            *out = v;
            return true;
        }
    }
    return false;
}

bool parseUnsigned64Flexible(const QJsonValue &val, quint64 *out)
{
    if (!out) return false;
    if (val.isDouble()) {
        const double d = val.toDouble();
        if (!std::isfinite(d) || d < 0.0 || std::floor(d) != d) return false;
        *out = val.toVariant().toULongLong();
        return true;
    }
    if (val.isString()) {
        const QString s = val.toString().trimmed();
        if (s.isEmpty()) return false;
        bool ok = false;
        if (s.startsWith(QStringLiteral("0x"), Qt::CaseInsensitive)) {
            const quint64 u = s.mid(2).toULongLong(&ok, 16);
            if (!ok) return false;
            *out = u;
            return true;
        }
        const quint64 u = s.toULongLong(&ok, 10);
        if (ok) {
            *out = u;
            return true;
        }
    }
    return false;
}

bool encodeNumericValue(ValueType type, const QJsonValue &val, QByteArray *outBytes, QString *err)
{
    if (!outBytes) return false;
    outBytes->clear();

    if (type == ValueType::Utf8) {
        const QByteArray utf8 = val.toVariant().toString().toUtf8();
        *outBytes = utf8;
        outBytes->append('\0');
        return true;
    }
    if (type == ValueType::Utf16) {
        const QString s = val.toVariant().toString();
        const int byteCount = (s.size() + 1) * 2;
        outBytes->resize(byteCount);
        std::memcpy(outBytes->data(), s.utf16(), size_t(byteCount));
        return true;
    }

    auto writeRaw = [&](auto v) {
        outBytes->resize(int(sizeof(v)));
        std::memcpy(outBytes->data(), &v, sizeof(v));
        return true;
    };

    if (type == ValueType::F32 || type == ValueType::F64) {
        double d = 0.0;
        if (!parseDoubleFlexible(val, &d)) {
            if (err) *err = QStringLiteral("invalid-float-value");
            return false;
        }
        if (type == ValueType::F32) return writeRaw(static_cast<float>(d));
        return writeRaw(d);
    }

    if (type == ValueType::U8 || type == ValueType::U16 || type == ValueType::U32 || type == ValueType::U64) {
        quint64 u = 0;
        if (!parseUnsigned64Flexible(val, &u)) {
            if (err) *err = QStringLiteral("invalid-unsigned-value");
            return false;
        }
        if (type == ValueType::U8) {
            if (u > 0xFFu) { if (err) *err = QStringLiteral("value-out-of-range"); return false; }
            return writeRaw(static_cast<quint8>(u));
        }
        if (type == ValueType::U16) {
            if (u > 0xFFFFu) { if (err) *err = QStringLiteral("value-out-of-range"); return false; }
            return writeRaw(static_cast<quint16>(u));
        }
        if (type == ValueType::U32) {
            if (u > 0xFFFFFFFFu) { if (err) *err = QStringLiteral("value-out-of-range"); return false; }
            return writeRaw(static_cast<quint32>(u));
        }
        return writeRaw(u);
    }

    qint64 s = 0;
    if (!parseSigned64Flexible(val, &s)) {
        if (err) *err = QStringLiteral("invalid-integer-value");
        return false;
    }
    if (type == ValueType::I8) {
        if (s < -128 || s > 127) { if (err) *err = QStringLiteral("value-out-of-range"); return false; }
        return writeRaw(static_cast<qint8>(s));
    }
    if (type == ValueType::I16) {
        if (s < -32768 || s > 32767) { if (err) *err = QStringLiteral("value-out-of-range"); return false; }
        return writeRaw(static_cast<qint16>(s));
    }
    if (type == ValueType::V8Smi) {
        if (s < kTagged31Min || s > kTagged31Max) {
            if (err) *err = QStringLiteral("value-out-of-range");
            return false;
        }
        const quint32 raw = static_cast<quint32>(static_cast<qint32>(s)) << 1;
        return writeRaw(raw);
    }
    if (type == ValueType::RubyFixnum) {
        if (s < kTagged31Min || s > kTagged31Max) {
            if (err) *err = QStringLiteral("value-out-of-range");
            return false;
        }
        const quint32 raw = (static_cast<quint32>(static_cast<qint32>(s)) << 1) | 1u;
        return writeRaw(raw);
    }
    if (type == ValueType::I32) {
        if (s < std::numeric_limits<qint32>::min() || s > std::numeric_limits<qint32>::max()) {
            if (err) *err = QStringLiteral("value-out-of-range");
            return false;
        }
        return writeRaw(static_cast<qint32>(s));
    }
    return writeRaw(s);
}

QJsonValue decodeNumericBytes(ValueType type, const quint8 *data, size_t size)
{
    if (!data) return QJsonValue();
    switch (type) {
    case ValueType::I8:
        if (size >= 1) { qint8 v = 0; std::memcpy(&v, data, 1); return QJsonValue(int(v)); }
        break;
    case ValueType::I16:
        if (size >= 2) { qint16 v = 0; std::memcpy(&v, data, 2); return QJsonValue(int(v)); }
        break;
    case ValueType::I32:
        if (size >= 4) { qint32 v = 0; std::memcpy(&v, data, 4); return QJsonValue(int(v)); }
        break;
    case ValueType::V8Smi:
        if (size >= 4) { qint32 v = 0; if (decodeV8Smi(data, &v)) return QJsonValue(int(v)); }
        break;
    case ValueType::RubyFixnum:
        if (size >= 4) { qint32 v = 0; if (decodeRubyFixnum(data, &v)) return QJsonValue(int(v)); }
        break;
    case ValueType::I64:
        if (size >= 8) { qint64 v = 0; std::memcpy(&v, data, 8); return QJsonValue(v); }
        break;
    case ValueType::U8:
        if (size >= 1) { quint8 v = 0; std::memcpy(&v, data, 1); return QJsonValue(int(v)); }
        break;
    case ValueType::U16:
        if (size >= 2) { quint16 v = 0; std::memcpy(&v, data, 2); return QJsonValue(int(v)); }
        break;
    case ValueType::U32:
        if (size >= 4) { quint32 v = 0; std::memcpy(&v, data, 4); return QJsonValue(qint64(v)); }
        break;
    case ValueType::U64:
        if (size >= 8) {
            quint64 v = 0; std::memcpy(&v, data, 8);
            if (v <= quint64(std::numeric_limits<qint64>::max())) return QJsonValue(qint64(v));
            return QJsonValue(QString::number(v));
        }
        break;
    case ValueType::F32:
        if (size >= 4) {
            float v = 0.0f; std::memcpy(&v, data, 4);
            return std::isfinite(v) ? QJsonValue(double(v)) : QJsonValue(QStringLiteral("NaN"));
        }
        break;
    case ValueType::F64:
        if (size >= 8) {
            double v = 0.0; std::memcpy(&v, data, 8);
            return std::isfinite(v) ? QJsonValue(v) : QJsonValue(QStringLiteral("NaN"));
        }
        break;
    case ValueType::Utf8: {
        size_t len = 0;
        while (len < size && data[len] != 0) ++len;
        return QJsonValue(QString::fromUtf8(reinterpret_cast<const char *>(data), int(len)));
    }
    case ValueType::Utf16: {
        const size_t chars = size / 2;
        const auto *u16 = reinterpret_cast<const char16_t *>(data);
        size_t len = 0;
        while (len < chars && u16[len] != 0) ++len;
        return QJsonValue(QString::fromUtf16(u16, int(len)));
    }
    }
    return QJsonValue();
}

bool readNumericAsDouble(ValueType type, const quint8 *data, double *out)
{
    if (!data || !out) return false;
    switch (type) {
    case ValueType::I8: { qint8 v; std::memcpy(&v, data, 1); *out = double(v); return true; }
    case ValueType::I16: { qint16 v; std::memcpy(&v, data, 2); *out = double(v); return true; }
    case ValueType::I32: { qint32 v; std::memcpy(&v, data, 4); *out = double(v); return true; }
    case ValueType::V8Smi: { qint32 v = 0; if (!decodeV8Smi(data, &v)) return false; *out = double(v); return true; }
    case ValueType::RubyFixnum: { qint32 v = 0; if (!decodeRubyFixnum(data, &v)) return false; *out = double(v); return true; }
    case ValueType::I64: { qint64 v; std::memcpy(&v, data, 8); *out = double(v); return true; }
    case ValueType::U8: { quint8 v; std::memcpy(&v, data, 1); *out = double(v); return true; }
    case ValueType::U16: { quint16 v; std::memcpy(&v, data, 2); *out = double(v); return true; }
    case ValueType::U32: { quint32 v; std::memcpy(&v, data, 4); *out = double(v); return true; }
    case ValueType::U64: { quint64 v; std::memcpy(&v, data, 8); *out = double(v); return true; }
    case ValueType::F32: { float v; std::memcpy(&v, data, 4); if (!std::isfinite(v)) return false; *out = double(v); return true; }
    case ValueType::F64: { double v; std::memcpy(&v, data, 8); if (!std::isfinite(v)) return false; *out = v; return true; }
    case ValueType::Utf8:
    case ValueType::Utf16: return false;
    }
    return false;
}

bool parseCompareOp(const QString &name, CompareOp *out)
{
    const QString k = name.trimmed().toLower();
    if (k.isEmpty() || k == QStringLiteral("exact")) { *out = CompareOp::Exact; return true; }
    if (k == QStringLiteral("range")) { *out = CompareOp::Range; return true; }
    if (k == QStringLiteral("unknown")) { *out = CompareOp::Unknown; return true; }
    if (k == QStringLiteral("changed")) { *out = CompareOp::Changed; return true; }
    if (k == QStringLiteral("unchanged")) { *out = CompareOp::Unchanged; return true; }
    if (k == QStringLiteral("increased")) { *out = CompareOp::Increased; return true; }
    if (k == QStringLiteral("decreased")) { *out = CompareOp::Decreased; return true; }
    if (k == QStringLiteral("increased_by")) { *out = CompareOp::IncreasedBy; return true; }
    if (k == QStringLiteral("decreased_by")) { *out = CompareOp::DecreasedBy; return true; }
    return false;
}

bool parseNumericQuery(const QJsonObject &params, CompareOp compareOp, NumericQuery *outQuery, QString *errCode)
{
    outQuery->op = compareOp;
    if (compareOp == CompareOp::Unknown || compareOp == CompareOp::Changed
        || compareOp == CompareOp::Unchanged || compareOp == CompareOp::Increased
        || compareOp == CompareOp::Decreased) {
        return true;
    }
    bool intLooking = true;
    const QJsonValue v = params.value(QStringLiteral("value"));
    if (!parseDoubleFlexible(v, &outQuery->target, &intLooking)) {
        *errCode = QStringLiteral("value-required");
        return false;
    }
    outQuery->hasExactI64 = parseSigned64Flexible(v, &outQuery->exactI64);
    outQuery->hasExactU64 = parseUnsigned64Flexible(v, &outQuery->exactU64);
    if (params.contains(QStringLiteral("float_tolerance")) && params.value(QStringLiteral("float_tolerance")).isDouble()) {
        outQuery->floatTol = qMax(0.0, params.value(QStringLiteral("float_tolerance")).toDouble());
    } else {
        outQuery->floatTol = intLooking ? 0.5 : 0.01;
    }
    if (compareOp == CompareOp::Range) {
        const QJsonValue vmax = params.value(QStringLiteral("value_max"));
        if (!parseDoubleFlexible(vmax, &outQuery->targetMax)) {
            *errCode = QStringLiteral("value-max-required");
            return false;
        }
        if (outQuery->targetMax < outQuery->target)
            std::swap(outQuery->target, outQuery->targetMax);
    }
    return true;
}

bool matchesInitialNumeric(ValueType type, const quint8 *data, const NumericQuery &q)
{
    if (q.op == CompareOp::Exact) {
        switch (type) {
        case ValueType::I8: {
            if (!q.hasExactI64 || q.exactI64 < -128 || q.exactI64 > 127) return false;
            qint8 v; std::memcpy(&v, data, 1); return v == qint8(q.exactI64);
        }
        case ValueType::I16: {
            if (!q.hasExactI64 || q.exactI64 < -32768 || q.exactI64 > 32767) return false;
            qint16 v; std::memcpy(&v, data, 2); return v == qint16(q.exactI64);
        }
        case ValueType::I32: {
            if (!q.hasExactI64 || q.exactI64 < std::numeric_limits<qint32>::min() || q.exactI64 > std::numeric_limits<qint32>::max()) return false;
            qint32 v; std::memcpy(&v, data, 4); return v == qint32(q.exactI64);
        }
        case ValueType::V8Smi: {
            if (!q.hasExactI64 || q.exactI64 < kTagged31Min || q.exactI64 > kTagged31Max) return false;
            qint32 v = 0;
            return decodeV8Smi(data, &v) && v == qint32(q.exactI64);
        }
        case ValueType::RubyFixnum: {
            if (!q.hasExactI64 || q.exactI64 < kTagged31Min || q.exactI64 > kTagged31Max) return false;
            qint32 v = 0;
            return decodeRubyFixnum(data, &v) && v == qint32(q.exactI64);
        }
        case ValueType::I64: {
            if (!q.hasExactI64) return false;
            qint64 v; std::memcpy(&v, data, 8); return v == q.exactI64;
        }
        case ValueType::U8: {
            if (!q.hasExactU64 || q.exactU64 > 0xFFu) return false;
            quint8 v; std::memcpy(&v, data, 1); return v == quint8(q.exactU64);
        }
        case ValueType::U16: {
            if (!q.hasExactU64 || q.exactU64 > 0xFFFFu) return false;
            quint16 v; std::memcpy(&v, data, 2); return v == quint16(q.exactU64);
        }
        case ValueType::U32: {
            if (!q.hasExactU64 || q.exactU64 > 0xFFFFFFFFu) return false;
            quint32 v; std::memcpy(&v, data, 4); return v == quint32(q.exactU64);
        }
        case ValueType::U64: {
            if (!q.hasExactU64) return false;
            quint64 v; std::memcpy(&v, data, 8); return v == q.exactU64;
        }
        case ValueType::F32: {
            float v; std::memcpy(&v, data, 4);
            return std::isfinite(v) && std::fabs(double(v) - q.target) <= q.floatTol;
        }
        case ValueType::F64: {
            double v; std::memcpy(&v, data, 8);
            return std::isfinite(v) && std::fabs(v - q.target) <= q.floatTol;
        }
        case ValueType::Utf8:
        case ValueType::Utf16:
            return false;
        }
    }
    if (q.op == CompareOp::Range) {
        double v = 0.0;
        if (!readNumericAsDouble(type, data, &v)) return false;
        return v >= q.target && v <= q.targetMax;
    }
    return false;
}

bool matchesNarrowNumeric(ValueType type, const quint8 *oldData, const quint8 *newData, const NumericQuery &q)
{
    if (q.op == CompareOp::Exact || q.op == CompareOp::Range)
        return matchesInitialNumeric(type, newData, q);

    // Exact integer comparison when possible, double comparison for floats
    if (!isFloatType(type)) {
        if (type == ValueType::U64) {
            quint64 o = 0, n = 0;
            std::memcpy(&o, oldData, 8);
            std::memcpy(&n, newData, 8);
            switch (q.op) {
            case CompareOp::Changed: return n != o;
            case CompareOp::Unchanged: return n == o;
            case CompareOp::Increased: return n > o;
            case CompareOp::Decreased: return n < o;
            case CompareOp::IncreasedBy: return q.hasExactU64 && n >= o && (n - o) == q.exactU64;
            case CompareOp::DecreasedBy: return q.hasExactU64 && o >= n && (o - n) == q.exactU64;
            default: return false;
            }
        }
        auto readI64 = [](ValueType t, const quint8 *p, qint64 *out) -> bool {
            switch (t) {
            case ValueType::I8: { qint8 v; std::memcpy(&v, p, 1); *out = v; return true; }
            case ValueType::I16: { qint16 v; std::memcpy(&v, p, 2); *out = v; return true; }
            case ValueType::I32: { qint32 v; std::memcpy(&v, p, 4); *out = v; return true; }
            case ValueType::V8Smi: { qint32 v = 0; if (!decodeV8Smi(p, &v)) return false; *out = v; return true; }
            case ValueType::RubyFixnum: { qint32 v = 0; if (!decodeRubyFixnum(p, &v)) return false; *out = v; return true; }
            case ValueType::I64: { qint64 v; std::memcpy(&v, p, 8); *out = v; return true; }
            case ValueType::U8: { quint8 v; std::memcpy(&v, p, 1); *out = v; return true; }
            case ValueType::U16: { quint16 v; std::memcpy(&v, p, 2); *out = v; return true; }
            case ValueType::U32: { quint32 v; std::memcpy(&v, p, 4); *out = v; return true; }
            default: return false;
            }
        };
        auto signedDiffEquals = [](qint64 lhs, qint64 rhs, qint64 delta) -> bool {
            if (delta >= 0) {
                return lhs >= rhs
                    && (static_cast<quint64>(lhs) - static_cast<quint64>(rhs)) == static_cast<quint64>(delta);
            }
            const quint64 absDelta = quint64(0) - static_cast<quint64>(delta);
            return rhs > lhs
                && (static_cast<quint64>(rhs) - static_cast<quint64>(lhs)) == absDelta;
        };
        qint64 o = 0, n = 0;
        if (!readI64(type, oldData, &o) || !readI64(type, newData, &n)) return false;
        switch (q.op) {
        case CompareOp::Changed: return n != o;
        case CompareOp::Unchanged: return n == o;
        case CompareOp::Increased: return n > o;
        case CompareOp::Decreased: return n < o;
        case CompareOp::IncreasedBy: return q.hasExactI64 && signedDiffEquals(n, o, q.exactI64);
        case CompareOp::DecreasedBy: return q.hasExactI64 && signedDiffEquals(o, n, q.exactI64);
        default: return false;
        }
    }

    double o = 0.0, n = 0.0;
    if (!readNumericAsDouble(type, oldData, &o) || !readNumericAsDouble(type, newData, &n))
        return false;
    switch (q.op) {
    case CompareOp::Changed: return std::fabs(n - o) > kFloatDiffEpsilon;
    case CompareOp::Unchanged: return std::fabs(n - o) <= kFloatDiffEpsilon;
    case CompareOp::Increased: return (n - o) > kFloatDiffEpsilon;
    case CompareOp::Decreased: return (o - n) > kFloatDiffEpsilon;
    case CompareOp::IncreasedBy: return std::fabs((n - o) - q.target) <= q.floatTol;
    case CompareOp::DecreasedBy: return std::fabs((o - n) - q.target) <= q.floatTol;
    default: return false;
    }
}

QString formatSignedOffset(qint64 delta)
{
    if (delta >= 0)
        return QStringLiteral("+0x%1").arg(QString::number(quint64(delta), 16).toUpper());
    return QStringLiteral("-0x%1").arg(QString::number(quint64(0) - static_cast<quint64>(delta), 16).toUpper());
}

} // namespace memory_cheat_detail

using namespace memory_cheat_detail;

// ============================================================================
// Candidate formatting & mirror discovery
// ============================================================================
QJsonArray MemoryCheatEngine::probeNearbyMirrors(quint64 address, ValueType type, const QJsonValue &liveValue,
                                                 const QList<ScanHitRecord> &allCandidates) const
{
    QJsonArray mirrors;
    QSet<quint64> seen;
    seen.insert(address);

    // 1. Check other candidates in our hit list within ±0x200
    for (const auto &other : allCandidates) {
        if (seen.contains(other.address)) continue;
        const quint64 diff = other.address > address ? (other.address - address) : (address - other.address);
        if (diff == 0 || diff > kMirrorProbeRadius) continue;
        seen.insert(other.address);
        const ValueType ot = static_cast<ValueType>(other.valueType);
        const QJsonObject cur = readValue(other.address, valueTypeName(ot));
        const bool curOk = cur.value(QStringLiteral("ok")).toBool();
        const QJsonValue curVal = cur.value(QStringLiteral("value"));
        if (isTaggedValueType(ot) && (!curOk || curVal.isNull() || curVal.isUndefined())) {
            continue;
        }
        const qint64 signedDelta = other.address >= address ? qint64(diff) : -qint64(diff);
        mirrors.append(QJsonObject{
            {"address", formatAddress(other.address)},
            {"offset", formatSignedOffset(signedDelta)},
            {"type", valueTypeName(ot)},
            {"value", curOk ? curVal : decodeNumericBytes(ot, other.rawValue, other.rawSize)},
            {"source", QStringLiteral("candidate")}
        });
    }

    // 2. Also probe raw ±0x200 memory window for identical values (catches display copies missed by narrow)
    if (!isStringType(type)) {
        const size_t valSize = size_t(valueTypeByteSize(type));
        double targetDouble = 0.0;
        const bool haveTarget = parseDoubleFlexible(liveValue, &targetDouble);
        if (valSize > 0 && haveTarget) {
            const quint64 startAddr = address > kMirrorProbeRadius ? (address - kMirrorProbeRadius) : 0;
            const quint64 endAddr = address + kMirrorProbeRadius;
            const size_t totalLen = size_t(endAddr - startAddr);
            std::vector<quint8> windowBuf(totalLen);
            // Try single read; if crossing a page boundary fails, read before & after halves
            bool haveBefore = false, haveAfter = false;
            if (readProcessBytes(startAddr, windowBuf.data(), totalLen)) {
                haveBefore = haveAfter = true;
            } else {
                const size_t beforeLen = size_t(address - startAddr);
                const size_t afterLen = size_t(endAddr - address);
                if (beforeLen > 0) haveBefore = readProcessBytes(startAddr, windowBuf.data(), beforeLen);
                if (afterLen > 0) haveAfter = readProcessBytes(address, windowBuf.data() + beforeLen, afterLen);
            }

            const size_t step = size_t(naturalAlignment(type));
            int extraAdded = 0;
            for (size_t pos = 0; pos + valSize <= totalLen && extraAdded < 6; pos += step) {
                const quint64 probeAddr = startAddr + pos;
                if (seen.contains(probeAddr)) continue;
                if (probeAddr < address && !haveBefore) continue;
                if (probeAddr >= address && !haveAfter) continue;
                double v = 0.0;
                if (!readNumericAsDouble(type, windowBuf.data() + pos, &v)) continue;
                const bool match = isFloatType(type) ? (std::fabs(v - targetDouble) <= 0.01) : (v == targetDouble);
                if (!match) continue;
                seen.insert(probeAddr);
                const qint64 signedDelta = qint64(probeAddr) - qint64(address);
                mirrors.append(QJsonObject{
                    {"address", formatAddress(probeAddr)},
                    {"offset", formatSignedOffset(signedDelta)},
                    {"type", valueTypeName(type)},
                    {"value", decodeNumericBytes(type, windowBuf.data() + pos, valSize)},
                    {"source", QStringLiteral("nearby_memory")}
                });
                ++extraAdded;
            }
        }
    }

    return mirrors;
}

QJsonObject MemoryCheatEngine::buildLocateResponse(const QString &action, int limit,
                                                   const QHash<QPair<quint64, quint8>, QJsonValue> &previousValues) const
{
    QJsonObject hitsByTypeObj;
    for (auto it = m_hitsByType.cbegin(); it != m_hitsByType.cend(); ++it) {
        hitsByTypeObj.insert(valueTypeName(static_cast<ValueType>(it.key())), qint64(it.value()));
    }

    auto typePriority = [&](quint8 vt) -> int {
        const int idx = m_scanTypes.indexOf(static_cast<ValueType>(vt));
        return idx >= 0 ? idx : int(m_scanTypes.size());
    };

    QJsonArray candidatesArr;
    quint64 droppedStale = 0;
    bool anyMirrors = false;
    if (m_scanMode == ScanMode::HitList && m_totalHits > 0) {
        const int takeCount = int(qMin<quint64>(quint64(limit), m_totalHits));
        QList<ScanHitRecord> sample;
        sample.reserve(takeCount);
        const bool prioritizeByEngineType = m_scanAutoMode && m_scanTypes.size() > 1
            && m_scanTypes.first() != ValueType::I32;
        if (!m_scanSpilled) {
            if (prioritizeByEngineType) {
                const int numBuckets = int(m_scanTypes.size()) + 1;
                QVector<QList<ScanHitRecord>> buckets(numBuckets);
                for (const auto &rec : std::as_const(m_inMemoryHits)) {
                    const int prio = qBound(0, typePriority(rec.valueType), numBuckets - 1);
                    if (buckets[prio].size() < takeCount) {
                        buckets[prio].append(rec);
                        if (prio == 0 && buckets[0].size() >= takeCount) break;
                    }
                }
                for (int b = 0; b < numBuckets && sample.size() < takeCount; ++b) {
                    for (const auto &rec : std::as_const(buckets[b])) {
                        sample.append(rec);
                        if (sample.size() >= takeCount) break;
                    }
                }
            } else {
                for (int i = 0; i < takeCount && i < m_inMemoryHits.size(); ++i)
                    sample.append(m_inMemoryHits[i]);
            }
        } else if (m_hitSpillFile && m_hitSpillFile->isOpen()) {
            quint64 prevPos = 0;
            const bool havePos = m_hitSpillFile->pos(&prevPos);
            if (m_hitSpillFile->seek(0)) {
                sample.resize(takeCount);
                size_t got = 0;
                if (m_hitSpillFile->readUpTo(sample.data(), size_t(takeCount) * sizeof(ScanHitRecord), &got)) {
                    sample.resize(int(got / sizeof(ScanHitRecord)));
                } else {
                    sample.clear();
                }
            }
            if (havePos) m_hitSpillFile->seek(prevPos);
            if (prioritizeByEngineType) {
                std::stable_sort(sample.begin(), sample.end(), [&](const ScanHitRecord &a, const ScanHitRecord &b) {
                    return typePriority(a.valueType) < typePriority(b.valueType);
                });
            }
        }

        const bool enrichMirrors = (m_totalHits <= 24);
        for (const auto &rec : std::as_const(sample)) {
            const ValueType vt = static_cast<ValueType>(rec.valueType);
            const QString vtName = valueTypeName(vt);
            const QJsonObject live = readValue(rec.address, vtName);
            const bool liveOk = live.value(QStringLiteral("ok")).toBool();
            const QJsonValue liveRawVal = live.value(QStringLiteral("value"));
            // Drop stale GC-relocated V8 Smi / Ruby Fixnum slots whose tag bit flipped into a pointer
            if (isTaggedValueType(vt) && (!liveOk || liveRawVal.isNull() || liveRawVal.isUndefined())) {
                ++droppedStale;
                continue;
            }
            const QJsonValue liveVal = liveOk
                ? liveRawVal
                : decodeNumericBytes(vt, rec.rawValue, rec.rawSize);
            const QPair<quint64, quint8> prevKey{rec.address, rec.valueType};
            QJsonObject entry{
                {"address", formatAddress(rec.address)},
                {"type", vtName},
                {"value", liveVal},
                {"previousValue", previousValues.contains(prevKey) ? previousValues.value(prevKey) : decodeNumericBytes(vt, rec.rawValue, rec.rawSize)},
                {"moduleOffset", formatModuleOffset(rec.address)}
            };
            if (enrichMirrors) {
                const QJsonArray mirrors = probeNearbyMirrors(rec.address, vt, liveVal, sample);
                if (!mirrors.isEmpty()) anyMirrors = true;
                entry.insert(QStringLiteral("nearbyMirrors"), mirrors);
            } else {
                entry.insert(QStringLiteral("nearbyMirrors"), QJsonArray{});
            }
            candidatesArr.append(entry);
        }
    }

    const quint64 effectiveTotalHits = (m_scanMode == ScanMode::HitList && !m_scanSpilled
                                        && m_totalHits <= quint64(limit) && droppedStale > 0)
        ? quint64(candidatesArr.size())
        : m_totalHits;

    QString nextAction;
    QString hint;
    if (m_scanMode == ScanMode::None) {
        nextAction = QStringLiteral("start_new_scan");
        hint = QStringLiteral("No active scan session. Call mem_locate_value with action=\"start\" to begin a new search.");
    } else if (m_scanMode == ScanMode::UnknownSnapshot) {
        nextAction = QStringLiteral("ask_user_to_change");
        hint = QStringLiteral("Unknown initial value snapshot captured (%1 MB across %2 chunks). Ask the user to change the target value in-game, then call mem_locate_value with action=\"narrow\" and compare=\"decreased\"/\"increased\"/\"changed\".")
                   .arg(QString::number(double(m_unknownSnapshotBytes) / (1024.0 * 1024.0), 'f', 1))
                   .arg(m_unknownSnapshotChunkCount);
    } else if (effectiveTotalHits == 0) {
        nextAction = QStringLiteral("escalate_unknown_scan");
        bool hasJsModule = false;
        for (const auto &m : std::as_const(m_modules)) {
            const QString ml = m.name.toLower();
            if (ml.contains(QStringLiteral("nw.dll")) || ml.contains(QStringLiteral("v8")) || ml.contains(QStringLiteral("node.dll"))) {
                hasJsModule = true;
                break;
            }
        }
        if (hasJsModule && !m_scanTypes.contains(ValueType::V8Smi)) {
            hint = QStringLiteral("0 matches found. This process has a V8/NW.js/Node module loaded — try type=\"v8_smi\" (2*n encoded integers), or escalate to compare=\"unknown\".");
        } else {
            hint = QStringLiteral("0 matches found. The value may be V8 Smi (type=\"v8_smi\"), Ruby Fixnum (type=\"ruby_fixnum\"), scaled, rounded, float-truncated, or obfuscated; try the engine-specific type, fast_scan=false, or escalate to compare=\"unknown\".");
        }
    } else if (effectiveTotalHits <= 4) {
        nextAction = QStringLiteral("ready_to_apply");
        hint = QStringLiteral("Converged to %1 candidate(s). Inspect candidates and nearbyMirrors, then apply via mem_apply_value_cheat (if mirror/display-copy pairs exist, write them together).").arg(effectiveTotalHits);
    } else {
        nextAction = QStringLiteral("ask_user_to_change");
        hint = QStringLiteral("%1 matches remain. Either run mem_locate_value with action=\"narrow\" and compare=\"unchanged\" after 1-2s to drop transient stack/GC buffers, or ask the user to change the value once more in-game and narrow with the new value (or increased/decreased/changed) until <= 4 candidates remain.").arg(effectiveTotalHits);
    }

    if (anyMirrors) {
        hint += QStringLiteral(" Nearby mirror/sibling addresses within ±0x200 were detected — one may be a UI display copy while another is the real gameplay value; consider writing mirror pairs together.");
    }

    return QJsonObject{
        {"ok", true},
        {"action", action},
        {"attachedPid", m_attached.pid},
        {"processName", m_attached.name},
        {"engineHint", m_attached.engineHint.isEmpty() ? QStringLiteral("native") : m_attached.engineHint},
        {"totalHits", qint64(effectiveTotalHits)},
        {"spilledToDisk", m_scanSpilled},
        {"hitsByType", hitsByTypeObj},
        {"candidates", candidatesArr},
        {"next_action", nextAction},
        {"hint", hint}
    };
}
