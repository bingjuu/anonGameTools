// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "bridge_spi/BridgeRpcCodec.h"

#include <QRegularExpression>
#include <QSet>
#include <cmath>

namespace agt::spi {

bool isSimpleScriptIdent(const QString &s)
{
    if (s.isEmpty()) return false;
    static const QRegularExpression re(QStringLiteral("^[A-Za-z_$][A-Za-z0-9_$]*$"));
    return re.match(s).hasMatch();
}

void splitScriptPath(const QString &fullPath, QString *objectIdOut, QJsonArray *pathOut)
{
    const QString trimmed = fullPath.trimmed();
    if (trimmed.isEmpty()) {
        if (objectIdOut) *objectIdOut = QString();
        if (pathOut) *pathOut = QJsonArray{};
        return;
    }
    if (trimmed.endsWith(QLatin1Char(']'))) {
        int depth = 0;
        bool inQuote = false;
        QChar quoteChar;
        int openPos = -1;
        for (int i = trimmed.size() - 1; i >= 0; --i) {
            const QChar ch = trimmed[i];
            if (inQuote) {
                if (ch == quoteChar && (i == 0 || trimmed[i - 1] != QLatin1Char('\\'))) inQuote = false;
                continue;
            }
            if (ch == QLatin1Char('"') || ch == QLatin1Char('\'')) {
                inQuote = true;
                quoteChar = ch;
            } else if (ch == QLatin1Char(']')) {
                ++depth;
            } else if (ch == QLatin1Char('[')) {
                --depth;
                if (depth == 0) {
                    openPos = i;
                    break;
                }
            }
        }
        if (openPos > 0) {
            const QString parent = trimmed.left(openPos);
            const QString inner = trimmed.mid(openPos + 1, trimmed.size() - openPos - 2).trimmed();
            bool okInt = false;
            const int idx = inner.toInt(&okInt);
            QJsonValue step;
            if (okInt && QString::number(idx) == inner) {
                step = QJsonObject{{QStringLiteral("index"), idx}};
            } else {
                QString key = inner;
                if (key.size() >= 2 && ((key.front() == QLatin1Char('"') && key.back() == QLatin1Char('"'))
                                        || (key.front() == QLatin1Char('\'') && key.back() == QLatin1Char('\'')))) {
                    key = key.mid(1, key.size() - 2);
                }
                step = QJsonObject{{QStringLiteral("key"), key}};
            }
            if (objectIdOut) *objectIdOut = parent;
            if (pathOut) *pathOut = QJsonArray{step};
            return;
        }
    }
    int lastDot = -1;
    bool inQuote = false;
    QChar quoteChar;
    int bracketDepth = 0;
    for (int i = 0; i < trimmed.size(); ++i) {
        const QChar ch = trimmed[i];
        if (inQuote) {
            if (ch == quoteChar && (i == 0 || trimmed[i - 1] != QLatin1Char('\\'))) inQuote = false;
            continue;
        }
        if (ch == QLatin1Char('"') || ch == QLatin1Char('\'')) {
            inQuote = true;
            quoteChar = ch;
        } else if (ch == QLatin1Char('[')) {
            ++bracketDepth;
        } else if (ch == QLatin1Char(']')) {
            if (bracketDepth > 0) --bracketDepth;
        } else if (ch == QLatin1Char('.') && bracketDepth == 0) {
            lastDot = i;
        }
    }
    if (lastDot > 0 && lastDot + 1 < trimmed.size()) {
        if (objectIdOut) *objectIdOut = trimmed.left(lastDot);
        if (pathOut) *pathOut = QJsonArray{trimmed.mid(lastDot + 1)};
        return;
    }
    if (objectIdOut) *objectIdOut = QStringLiteral("window");
    if (pathOut) *pathOut = QJsonArray{trimmed};
}

QString appendScriptStep(const QString &base, const QJsonValue &step)
{
    if (step.isObject()) {
        const QJsonObject obj = step.toObject();
        if (obj.contains(QStringLiteral("index"))) {
            return base + QStringLiteral("[%1]").arg(obj.value(QStringLiteral("index")).toInt());
        }
        const QString key = obj.value(QStringLiteral("key")).toString();
        const QString escaped = QString(key).replace(QLatin1Char('\\'), QStringLiteral("\\\\")).replace(QLatin1Char('"'), QStringLiteral("\\\""));
        return base + QStringLiteral("[\"%1\"]").arg(escaped);
    }
    const QString name = step.toString();
    if (name.isEmpty()) return base;
    if (base.isEmpty()) return name;
    if (isSimpleScriptIdent(name)) return base + QLatin1Char('.') + name;
    const QString escaped = QString(name).replace(QLatin1Char('\\'), QStringLiteral("\\\\")).replace(QLatin1Char('"'), QStringLiteral("\\\""));
    return base + QStringLiteral("[\"%1\"]").arg(escaped);
}

QString joinScriptPath(const QString &objectId, const QString &member, const QJsonArray &pathArr)
{
    QString base = objectId.trimmed();
    if (base == QLatin1String("window") || base == QLatin1String("globalThis")) {
        base.clear();
    }
    if (!pathArr.isEmpty()) {
        QString cur = base;
        for (const QJsonValue &step : pathArr) {
            cur = appendScriptStep(cur, step);
        }
        return cur;
    }
    const QString mem = member.trimmed();
    if (mem.isEmpty()) return base;
    if (!base.isEmpty() && (mem.startsWith(base + QLatin1Char('.')) || mem.startsWith(base + QLatin1Char('[')))) {
        return mem;
    }
    return appendScriptStep(base, QJsonValue(mem));
}

QJsonValue parseScriptLiteralValue(const QString &rawText)
{
    const QString s = rawText.trimmed();
    if (s.compare(QStringLiteral("true"), Qt::CaseInsensitive) == 0) return QJsonValue(true);
    if (s.compare(QStringLiteral("false"), Qt::CaseInsensitive) == 0) return QJsonValue(false);
    if (!s.isEmpty()) {
        bool okInt = false;
        const qint64 iv = s.toLongLong(&okInt, 10);
        if (okInt && !s.contains(QLatin1Char('.')) && !s.contains(QLatin1Char('e'), Qt::CaseInsensitive)) {
            return QJsonValue(iv);
        }
        bool okDbl = false;
        const double dv = s.toDouble(&okDbl);
        if (okDbl && std::isfinite(dv)) {
            return QJsonValue(dv);
        }
    }
    return QJsonValue(rawText);
}

QJsonValue parseTypedWriteValue(const QJsonObject &valObj)
{
    if (valObj.value(QStringLiteral("null")).toBool()) return QJsonValue::Null;
    if (valObj.contains(QStringLiteral("text"))) {
        return parseScriptLiteralValue(valObj.value(QStringLiteral("text")).toString());
    }
    if (valObj.contains(QStringLiteral("value"))) {
        return valObj.value(QStringLiteral("value"));
    }
    return QJsonValue::Null;
}

QJsonObject makeScriptTypedValue(const QJsonValue &val, const QString &typeHint)
{
    if (val.isNull() || val.isUndefined()) {
        return QJsonObject{
            {QStringLiteral("type"), typeHint.isEmpty() ? QStringLiteral("null") : typeHint},
            {QStringLiteral("null"), true}
        };
    }
    QString type = typeHint.trimmed().toLower();
    QString text;
    if (val.isBool()) {
        type = QStringLiteral("bool");
        text = val.toBool() ? QStringLiteral("true") : QStringLiteral("false");
    } else if (val.isDouble()) {
        type = QStringLiteral("number");
        const double d = val.toDouble();
        if (std::isfinite(d) && std::floor(d) == d && d >= -9007199254740992.0 && d <= 9007199254740992.0) {
            text = QString::number(static_cast<qint64>(d));
        } else {
            text = QString::number(d, 'g', 15);
        }
    } else {
        if (type.isEmpty() || type == QLatin1String("str")) type = QStringLiteral("string");
        else if (type == QLatin1String("int") || type == QLatin1String("float") || type == QLatin1String("double")) type = QStringLiteral("number");
        else if (type == QLatin1String("boolean")) type = QStringLiteral("bool");
        text = val.toString();
    }
    return QJsonObject{
        {QStringLiteral("type"), type},
        {QStringLiteral("null"), false},
        {QStringLiteral("text"), text}
    };
}

bool isTransportFailureCode(const QString &err)
{
    return err == QLatin1String("not-connected")
        || err == QLatin1String("ws-disconnected")
        || err == QLatin1String("cdp-timeout")
        || err == QLatin1String("detached")
        || err == QLatin1String("disconnected")
        || err == QLatin1String("session-changed")
        || err == QLatin1String("timeout");
}

QJsonArray adaptScriptCandidates(const QJsonArray &matches, const QString &runtimeTag, bool isValuesSearch)
{
    QJsonArray candidates;
    for (const QJsonValue &item : matches) {
        const QJsonObject m = item.toObject();
        const QString fullPath = m.value(QStringLiteral("path")).toString();
        if (fullPath.isEmpty()) continue;
        QString objId;
        QJsonArray stepPath;
        splitScriptPath(fullPath, &objId, &stepPath);
        const QString typeStr = m.value(QStringLiteral("adapter")).toString(runtimeTag);
        const QString label = m.value(QStringLiteral("label")).toString(m.value(QStringLiteral("name")).toString(fullPath));
        QJsonObject cand{
            {QStringLiteral("objectId"), objId},
            {QStringLiteral("type"), typeStr},
            {QStringLiteral("name"), label},
            {QStringLiteral("source"), runtimeTag},
            {QStringLiteral("fullPath"), fullPath},
            {QStringLiteral("value"), m.value(QStringLiteral("value"))},
            {QStringLiteral("valueType"), m.value(QStringLiteral("type")).toString()},
            {QStringLiteral("writable"), m.value(QStringLiteral("writable")).toBool(true)}
        };
        if (m.contains(QStringLiteral("score"))) cand[QStringLiteral("score")] = m.value(QStringLiteral("score"));
        if (m.contains(QStringLiteral("frozen"))) cand[QStringLiteral("frozen")] = m.value(QStringLiteral("frozen"));
        if (isValuesSearch) {
            cand[QStringLiteral("member")] = stepPath;
        } else {
            cand[QStringLiteral("path")] = stepPath;
        }
        candidates.append(cand);
    }
    return candidates;
}

bool isAlreadyInTargetState(const QJsonObject &obj)
{
    if (obj.value(QStringLiteral("alreadyInTargetState")).toBool()) return true;
    const QJsonArray results = obj.value(QStringLiteral("results")).toArray();
    if (results.isEmpty()) return false;
    for (const QJsonValue &rv : results) {
        const QJsonObject ro = rv.toObject();
        if (!ro.value(QStringLiteral("ok")).toBool(false)) return false;
        const bool subAlready = ro.value(QStringLiteral("alreadyInTargetState")).toBool()
            || ro.value(QStringLiteral("result")).toObject().value(QStringLiteral("alreadyInTargetState")).toBool();
        if (!subAlready) return false;
    }
    return true;
}

QString firstFailedResultError(const QJsonObject &obj)
{
    for (const QJsonValue &rv : obj.value(QStringLiteral("results")).toArray()) {
        const QJsonObject ro = rv.toObject();
        if (!ro.value(QStringLiteral("ok")).toBool(true)) {
            const QString err = ro.value(QStringLiteral("error")).toString();
            if (!err.isEmpty()) return err;
        }
    }
    return {};
}

QJsonObject normalizeScriptBridgeCapabilities(const QString &runtimeKey, const QJsonObject &rawCaps)
{
    QJsonObject out = rawCaps;
    out[QStringLiteral("runtime")] = runtimeKey;

    QSet<QString> capSet;
    for (const QJsonValue &v : rawCaps.value(QStringLiteral("capabilities")).toArray()) {
        capSet.insert(v.toString());
    }
    const auto hasCap = [&](const char *name) {
        return capSet.isEmpty() || capSet.contains(QLatin1String(name));
    };
    const QJsonObject avail{{QStringLiteral("status"), QStringLiteral("available")}};
    if (hasCap("stats.find") || hasCap("values.search")) {
        out[QStringLiteral("stats.find")] = avail;
        out[QStringLiteral("values.search")] = avail;
    }
    if (hasCap("object.inspect")) out[QStringLiteral("object.inspect")] = avail;
    if (hasCap("member.read")) out[QStringLiteral("members.read")] = avail;
    if (hasCap("member.write")) out[QStringLiteral("members.write")] = avail;
    if (hasCap("progression.inspect")) out[QStringLiteral("progression")] = avail;
    if (hasCap("cheats.apply")) out[QStringLiteral("cheats.apply")] = avail;
    if (hasCap("mosaic.candidates") || hasCap("mosaic.apply")) out[QStringLiteral("mosaic.basic")] = avail;
    if (hasCap("speed.set")) out[QStringLiteral("timeScale")] = avail;
    return out;
}

ScriptStatPageResult pageScriptStatCandidates(const QJsonArray &allCands,
                                              int cursorOffset,
                                              int pageSize,
                                              bool offsetApplied,
                                              int rawTotal,
                                              bool rawTruncated)
{
    ScriptStatPageResult out;
    const int safeOffset = qMax(0, cursorOffset);
    const int safePageSize = qBound(1, pageSize, 256);

    if (offsetApplied) {
        const int take = qMin(allCands.size(), safePageSize);
        for (int i = 0; i < take; ++i) out.candidates.append(allCands.at(i));
        const bool hasNextPage = (allCands.size() > safePageSize);
        const int nextOffset = safeOffset + take;
        out.totalMatched = qMax(rawTotal, safeOffset + allCands.size());
        const bool truncated = rawTruncated || (!hasNextPage && out.totalMatched > nextOffset);
        out.pageInfo = QJsonObject{
            {QStringLiteral("hasNextPage"), hasNextPage},
            {QStringLiteral("endCursor"), hasNextPage ? QString::number(nextOffset) : QString()},
            {QStringLiteral("totalKnown"), out.totalMatched}
        };
        if (truncated) out.pageInfo[QStringLiteral("truncated")] = true;
        return out;
    }

    const int startIdx = qMin(safeOffset, allCands.size());
    const int endIdx = qMin(allCands.size(), startIdx + safePageSize);
    for (int i = startIdx; i < endIdx; ++i) out.candidates.append(allCands.at(i));
    const bool hasNextPage = (endIdx < allCands.size());
    out.totalMatched = qMax(rawTotal, allCands.size());
    const bool truncated = rawTruncated || (!hasNextPage && out.totalMatched > endIdx);
    out.pageInfo = QJsonObject{
        {QStringLiteral("hasNextPage"), hasNextPage},
        {QStringLiteral("endCursor"), hasNextPage ? QString::number(endIdx) : QString()},
        {QStringLiteral("totalKnown"), out.totalMatched}
    };
    if (truncated) out.pageInfo[QStringLiteral("truncated")] = true;
    return out;
}

QJsonObject adaptScriptMosaicInspect(const QJsonObject &raw,
                                     const QJsonObject &originalArgs,
                                     bool includeAdapterField)
{
    const QString query = originalArgs.value(QStringLiteral("query")).toString().trimmed();
    const bool includeAll = originalArgs.value(QStringLiteral("includeAll")).toBool(false);
    const int limit = qBound(1, originalArgs.value(QStringLiteral("limit")).toInt(50), 256);

    const auto matchesQuery = [&](const QJsonObject &c) -> bool {
        if (query.isEmpty()) return true;
        for (const char *k : {"name", "id", "tag", "path", "kind", "label"}) {
            if (c.value(QLatin1String(k)).toString().contains(query, Qt::CaseInsensitive)) return true;
        }
        return false;
    };
    const auto isStrongCandidate = [](const QJsonObject &c) -> bool {
        const QJsonValue conf = c.value(QStringLiteral("confidence"));
        if (conf.isDouble()) return conf.toDouble() >= 0.85;
        if (conf.isString()) {
            const QString s = conf.toString().trimmed();
            return s.isEmpty() || s.compare(QLatin1String("weak"), Qt::CaseInsensitive) != 0;
        }
        return true; // direct Pixi/picture/DOM/image layer candidate without numeric heuristic score
    };

    QList<QJsonObject> strongItems;
    QList<QJsonObject> weakItems;
    int strongCount = 0;
    int weakIgnoredCount = 0;
    for (const QJsonValue &item : raw.value(QStringLiteral("candidates")).toArray()) {
        QJsonObject c = item.toObject();
        c[QStringLiteral("objectId")] = c.value(QStringLiteral("id")).toString();
        if (!matchesQuery(c)) continue;
        if (isStrongCandidate(c)) {
            ++strongCount;
            strongItems.append(c);
        } else if (includeAll) {
            weakItems.append(c);
        } else {
            ++weakIgnoredCount;
        }
    }

    QJsonArray cands, renderers, switches;
    const auto emitItem = [&](const QJsonObject &c) {
        if (cands.size() >= limit) return;
        const QString kind = c.value(QStringLiteral("kind")).toString();
        if (kind.contains(QLatin1String("switch"), Qt::CaseInsensitive)
            || kind.contains(QLatin1String("var"), Qt::CaseInsensitive)) {
            switches.append(c);
        } else {
            renderers.append(c);
        }
        cands.append(c);
    };
    for (const QJsonObject &c : strongItems) emitItem(c);
    for (const QJsonObject &c : weakItems) emitItem(c);

    QJsonObject adapted{
        {QStringLiteral("candidates"), cands},
        {QStringLiteral("renderers"), renderers},
        {QStringLiteral("switches"), switches},
        {QStringLiteral("strongCount"), strongCount},
        {QStringLiteral("weakIgnoredCount"), weakIgnoredCount},
        {QStringLiteral("total"), cands.size()},
        {QStringLiteral("assessment"), strongCount == 0
            ? QStringLiteral("no-runtime-mosaic-detected")
            : QStringLiteral("runtime-mosaic-candidates-found")}
    };
    if (includeAdapterField && raw.contains(QStringLiteral("adapter"))) {
        adapted[QStringLiteral("adapter")] = raw.value(QStringLiteral("adapter"));
    }
    return adapted;
}

} // namespace agt::spi
