#include "detail/AgentBackendImpls.h"
#include "detail/UnityAgentControllerInternal.h"

namespace unity_agent_detail {

// ---- Web CDP / Ren'Py script path & value adapters (shared single owner) ----
bool isSimpleIdent(const QString &s)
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
    if (isSimpleIdent(name)) return base + QLatin1Char('.') + name;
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

} // namespace unity_agent_detail

using namespace unity_agent_detail;

namespace agt::agent::detail {

namespace {

class WebCdpGameBackend final : public IAgentGameBackend
{
public:
    explicit WebCdpGameBackend(agt::spi::IGameBridge *bridge)
        : m_bridge(bridge) {}

    GameBackendKind kind() const override { return GameBackendKind::WebCdp; }
    QString backendKey() const override { return QStringLiteral("web-cdp"); }

    bool isConnected() const override
    {
        return m_bridge && m_bridge->bridgeKey() == QLatin1String("web-cdp") && m_bridge->isConnected();
    }

    bool matchesSession(const GameSession &session) const override
    {
        return isConnected() && m_bridge->session().port == session.port;
    }

    QJsonObject normalizeCapabilities(const QJsonObject &rawCaps) const override
    {
        return normalizeBackendCapabilities(GameBackendKind::WebCdp, rawCaps);
    }

    void cancelPending(const QString &requestId) override
    {
        if (m_bridge && !requestId.isEmpty()) m_bridge->cancelRequest(requestId);
    }

    void dispatch(const QString &path,
                  const QJsonObject &args,
                  const QString &stage,
                  const QJsonObject &requestCaps,
                  const QJsonObject &evidence,
                  const BackendDispatchCallbacks &callbacks) override
    {
        if (!isConnected()) {
            const bool uncertain = (stage == QLatin1String("write") || stage == QLatin1String("verify")
                                    || stage == QLatin1String("mosaic-apply") || stage == QLatin1String("cheats-apply")
                                    || stage == QLatin1String("command"));
            if (callbacks.onFail) callbacks.onFail(QStringLiteral("session-disconnected"), uncertain ? QStringLiteral("unknown") : QStringLiteral("failed"));
            return;
        }

        QString action;
        QJsonObject cdpArgs;
        QJsonValue computedWriteTarget;

        if (path == QLatin1String("/capabilities")) {
            action = QStringLiteral("capabilities");
        } else if (path == QLatin1String("/stats/find")) {
            action = QStringLiteral("stats.find");
            QString q = args.value(QStringLiteral("query")).toString().trimmed();
            if (q.isEmpty()) q = args.value(QStringLiteral("category")).toString().trimmed();
            cdpArgs[QStringLiteral("query")] = q;
            cdpArgs[QStringLiteral("maxResults")] = args.value(QStringLiteral("limit")).toInt(40);
        } else if (path == QLatin1String("/values/search")) {
            action = QStringLiteral("values.search");
            cdpArgs[QStringLiteral("value")] = parseScriptLiteralValue(args.value(QStringLiteral("text")).toString());
            if (!args.value(QStringLiteral("searchId")).toString().isEmpty()) {
                cdpArgs[QStringLiteral("searchId")] = args.value(QStringLiteral("searchId")).toString();
            }
            cdpArgs[QStringLiteral("maxResults")] = args.value(QStringLiteral("limit")).toInt(50);
        } else if (path == QLatin1String("/objects/inspect")) {
            action = QStringLiteral("object.inspect");
            QString objPath = args.value(QStringLiteral("objectId")).toString().trimmed();
            if (objPath == QLatin1String("window") || objPath == QLatin1String("globalThis")) objPath.clear();
            cdpArgs[QStringLiteral("path")] = objPath;
        } else if (path == QLatin1String("/objects/read")) {
            action = QStringLiteral("member.read");
            cdpArgs[QStringLiteral("path")] = joinScriptPath(
                args.value(QStringLiteral("objectId")).toString(),
                args.value(QStringLiteral("member")).toString(),
                args.value(QStringLiteral("path")).toArray());
        } else if (path == QLatin1String("/objects/write")) {
            action = QStringLiteral("member.write");
            const QString fullPath = joinScriptPath(
                args.value(QStringLiteral("objectId")).toString(),
                args.value(QStringLiteral("member")).toString(),
                args.value(QStringLiteral("path")).toArray());
            const QString op = args.value(QStringLiteral("operation")).toString(QStringLiteral("set"));
            QJsonValue targetVal = parseTypedWriteValue(args.value(QStringLiteral("value")).toObject());
            if (op == QLatin1String("add")) {
                bool okBefore = false;
                const double beforeNum = evidence.value(QStringLiteral("before")).toObject().value(QStringLiteral("text")).toString().toDouble(&okBefore);
                if (!okBefore || !targetVal.isDouble()) {
                    if (callbacks.onToolError) callbacks.onToolError(QStringLiteral("invalid-write-contract"), QStringLiteral("not-executed"), {});
                    return;
                }
                const double sum = beforeNum + targetVal.toDouble();
                targetVal = (std::floor(sum) == sum && sum >= -9007199254740992.0 && sum <= 9007199254740992.0)
                    ? QJsonValue(static_cast<qint64>(sum))
                    : QJsonValue(sum);
            }
            computedWriteTarget = targetVal;
            cdpArgs[QStringLiteral("path")] = fullPath;
            cdpArgs[QStringLiteral("value")] = targetVal;
            cdpArgs[QStringLiteral("refresh")] = true;
        } else if (path == QLatin1String("/progression/inspect")) {
            action = QStringLiteral("progression.inspect");
        } else if (path == QLatin1String("/cheats/apply")) {
            action = QStringLiteral("cheats.apply");
            QJsonArray batchWrite, freezeArr, unfreezeArr;
            bool unfreezeAll = false;
            const bool isRpgMaker = requestCaps.value(QStringLiteral("adapter")).toString() == QLatin1String("rpgmaker");
            for (const QJsonValue &item : args.value(QStringLiteral("actions")).toArray()) {
                const QJsonObject act = item.toObject();
                const QString t = act.value(QStringLiteral("type")).toString(act.value(QStringLiteral("mode")).toString()).trimmed().toLower();
                const QString fullPath = joinScriptPath(
                    act.value(QStringLiteral("objectId")).toString(),
                    act.value(QStringLiteral("member")).toString(),
                    act.value(QStringLiteral("path")).toArray());
                if (t == QLatin1String("batch-write")) {
                    const QJsonValue v = act.value(QStringLiteral("value")).isObject()
                        ? parseTypedWriteValue(act.value(QStringLiteral("value")).toObject())
                        : act.value(QStringLiteral("value"));
                    const QString op = act.value(QStringLiteral("operation")).toString(QStringLiteral("set")).trimmed().toLower();
                    batchWrite.append(QJsonObject{
                        {QStringLiteral("path"), fullPath},
                        {QStringLiteral("operation"), op.isEmpty() ? QStringLiteral("set") : op},
                        {QStringLiteral("value"), v},
                        {QStringLiteral("refresh"), true}
                    });
                } else if (t == QLatin1String("freeze")) {
                    const QJsonValue v = act.value(QStringLiteral("value")).isObject()
                        ? parseTypedWriteValue(act.value(QStringLiteral("value")).toObject())
                        : act.value(QStringLiteral("value"));
                    freezeArr.append(QJsonObject{{QStringLiteral("path"), fullPath}, {QStringLiteral("value"), v}});
                } else if (t == QLatin1String("unfreeze")) {
                    if (act.value(QStringLiteral("all")).toBool()) {
                        unfreezeAll = true;
                    } else {
                        const QString id = act.value(QStringLiteral("freezeId")).toString(fullPath).trimmed();
                        if (id.isEmpty()) {
                            if (callbacks.onToolError) {
                                callbacks.onToolError(QStringLiteral("invalid-cheat-action"), QStringLiteral("not-executed"), QJsonObject{
                                    {QStringLiteral("hint"), QStringLiteral("unfreeze requires all:true, freezeId, or objectId + member/path.")}
                                });
                            }
                            return;
                        }
                        unfreezeArr.append(id);
                    }
                } else if (t == QLatin1String("clear-all")) {
                    unfreezeAll = true;
                } else if (t == QLatin1String("noclip") && isRpgMaker) {
                    cdpArgs[QStringLiteral("noclip")] = act.contains(QStringLiteral("enabled")) ? act.value(QStringLiteral("enabled")).toBool(true) : true;
                } else {
                    if (callbacks.onToolError) {
                        callbacks.onToolError(QStringLiteral("unsupported-cheat-action"), QStringLiteral("not-executed"), QJsonObject{
                            {QStringLiteral("actionType"), t}, {QStringLiteral("backend"), QStringLiteral("web-cdp")}
                        });
                    }
                    return;
                }
            }
            if (!batchWrite.isEmpty()) cdpArgs[QStringLiteral("batchWrite")] = batchWrite;
            if (!freezeArr.isEmpty()) cdpArgs[QStringLiteral("freeze")] = freezeArr;
            if (!unfreezeArr.isEmpty()) cdpArgs[QStringLiteral("unfreeze")] = unfreezeArr;
            if (unfreezeAll) cdpArgs[QStringLiteral("unfreezeAll")] = true;
            if (cdpArgs.isEmpty()) {
                if (callbacks.onToolError) callbacks.onToolError(QStringLiteral("unsupported-cheat-action"), QStringLiteral("not-executed"), {});
                return;
            }
        } else if (path == QLatin1String("/mosaic/candidates")) {
            action = QStringLiteral("mosaic.candidates");
        } else if (path == QLatin1String("/mosaic/apply") || path == QLatin1String("/mosaic/revert")) {
            action = QStringLiteral("mosaic.apply");
            const bool isRevert = (path == QLatin1String("/mosaic/revert")) || args.value(QStringLiteral("revert")).toBool();
            if (isRevert) {
                cdpArgs[QStringLiteral("action")] = QStringLiteral("restoreAll");
            } else {
                const QJsonArray rawActions = args.value(QStringLiteral("actions")).toArray();
                bool hasSpecialMode = false;
                QJsonArray batchActions, ids;
                for (const QJsonValue &item : rawActions) {
                    const QJsonObject a = item.toObject();
                    const QString m = a.value(QStringLiteral("mode")).toString().trimmed().toLower();
                    const QString oid = a.value(QStringLiteral("objectId")).toString();
                    if (!oid.isEmpty()) ids.append(oid);
                    if (m == QLatin1String("set-switch")) {
                        hasSpecialMode = true;
                        QJsonObject sub{{QStringLiteral("action"), QStringLiteral("set-switch")}, {QStringLiteral("id"), oid}};
                        if (a.contains(QStringLiteral("switchId"))) sub[QStringLiteral("switchId")] = a.value(QStringLiteral("switchId"));
                        if (a.contains(QStringLiteral("value"))) sub[QStringLiteral("value")] = parseScriptLiteralValue(a.value(QStringLiteral("value")).toVariant().toString());
                        batchActions.append(sub);
                    } else if (m == QLatin1String("hide-picture")) {
                        hasSpecialMode = true;
                        QJsonObject sub{{QStringLiteral("action"), QStringLiteral("hide-picture")}, {QStringLiteral("id"), oid}};
                        if (a.contains(QStringLiteral("pictureId"))) sub[QStringLiteral("pictureId")] = a.value(QStringLiteral("pictureId"));
                        batchActions.append(sub);
                    } else {
                        batchActions.append(QJsonObject{{QStringLiteral("action"), QStringLiteral("hide")}, {QStringLiteral("id"), oid}});
                    }
                }
                if (hasSpecialMode) {
                    cdpArgs[QStringLiteral("actions")] = batchActions;
                } else {
                    cdpArgs[QStringLiteral("action")] = QStringLiteral("hide");
                    if (!ids.isEmpty()) cdpArgs[QStringLiteral("ids")] = ids;
                }
            }
        } else if (path == QLatin1String("/time/scale")) {
            action = QStringLiteral("speed.set");
            cdpArgs[QStringLiteral("multiplier")] = args.value(QStringLiteral("multiplier")).toDouble(1.0);
        } else {
            if (callbacks.onToolError) callbacks.onToolError(QStringLiteral("unsupported-web-cdp-route"), QStringLiteral("not-executed"), {});
            return;
        }

        const QString ctrlState = stage == QLatin1String("write") ? QStringLiteral("writing")
                                : stage == QLatin1String("verify") ? QStringLiteral("verifying")
                                                                   : QStringLiteral("reading");
        if (callbacks.onStageStarted) callbacks.onStageStarted(stage, ctrlState);

        struct InvokeState {
            bool returned = false;
            bool inlineFired = false;
            QString reqId;
            agt::spi::BridgeRpcEnvelope inlineEnv;
        };
        const QJsonObject capturedArgs = args;
        auto invokeState = std::make_shared<InvokeState>();
        auto dispatchEnv = [invokeState, path, stage, capturedArgs, computedWriteTarget, callbacks](const agt::spi::BridgeRpcEnvelope &env) {
            const QString reqId = !invokeState->reqId.isEmpty() ? invokeState->reqId : env.requestId;
            if (callbacks.isStillCurrent && !callbacks.isStillCurrent(reqId)) return;

            if (!env.ok) {
                if (callbacks.isSameSession && !callbacks.isSameSession()) {
                    if (callbacks.onFail) callbacks.onFail(QStringLiteral("session-changed"), QStringLiteral("failed"));
                    return;
                }
                const QString &err = env.error;
                if (isTransportFailureCode(err)
                    && (stage == QLatin1String("write") || stage == QLatin1String("verify")
                        || stage == QLatin1String("mosaic-apply") || stage == QLatin1String("cheats-apply")
                        || stage == QLatin1String("command"))) {
                    if (callbacks.onFail) callbacks.onFail(err.isEmpty() ? QStringLiteral("web-cdp-error") : err, QStringLiteral("unknown"));
                    return;
                }
                if (callbacks.onEnvelope) {
                    callbacks.onEnvelope(reqId, path, QJsonObject{{QStringLiteral("state"), QStringLiteral("not-executed")},
                                                                  {QStringLiteral("error"), err.isEmpty() ? QStringLiteral("web-cdp-error") : err}});
                }
                return;
            }

            const QJsonObject &raw = env.result;
            QJsonObject adapted;
            QString envState = QStringLiteral("completed");

            if (path == QLatin1String("/capabilities")) {
                adapted = normalizeBackendCapabilities(GameBackendKind::WebCdp, raw);
            } else if (path == QLatin1String("/stats/find")) {
                QJsonArray matches = raw.value(QStringLiteral("matches")).toArray();
                if (capturedArgs.contains(QStringLiteral("currentValue")) && !capturedArgs.value(QStringLiteral("currentValue")).isNull()) {
                    const QString wantText = capturedArgs.value(QStringLiteral("currentValue")).toVariant().toString().trimmed();
                    bool wantNumOk = false;
                    const double wantNum = wantText.toDouble(&wantNumOk);
                    if (!wantText.isEmpty()) {
                        QJsonArray filtered;
                        for (const QJsonValue &m : matches) {
                            const QJsonValue mv = m.toObject().value(QStringLiteral("value"));
                            if (wantNumOk && mv.isDouble() && std::fabs(mv.toDouble() - wantNum) <= 0.01) filtered.append(m);
                            else if (mv.toVariant().toString().compare(wantText, Qt::CaseInsensitive) == 0) filtered.append(m);
                        }
                        matches = filtered;
                    }
                }
                const QJsonArray cands = adaptScriptCandidates(matches, QStringLiteral("web-cdp"), false);
                adapted = QJsonObject{{QStringLiteral("adapter"), raw.value(QStringLiteral("adapter"))},
                                      {QStringLiteral("totalMatched"), cands.size()}, {QStringLiteral("candidates"), cands}};
            } else if (path == QLatin1String("/values/search")) {
                const QJsonArray cands = adaptScriptCandidates(raw.value(QStringLiteral("matches")).toArray(), QStringLiteral("web-cdp"), true);
                adapted = QJsonObject{{QStringLiteral("adapter"), raw.value(QStringLiteral("adapter"))},
                                      {QStringLiteral("searchId"), raw.value(QStringLiteral("searchId"))},
                                      {QStringLiteral("total"), raw.value(QStringLiteral("totalCandidates")).toInt(cands.size())},
                                      {QStringLiteral("candidates"), cands}};
            } else if (path == QLatin1String("/objects/inspect")) {
                QJsonArray members, entries;
                const bool isArray = raw.value(QStringLiteral("type")).toString() == QLatin1String("array");
                for (const QJsonValue &item : raw.value(QStringLiteral("members")).toArray()) {
                    const QJsonObject m = item.toObject();
                    const QString mName = m.value(QStringLiteral("name")).toString();
                    const QString mType = m.value(QStringLiteral("type")).toString();
                    const bool writable = (mType == QLatin1String("number") || mType == QLatin1String("string")
                                           || mType == QLatin1String("boolean") || mType == QLatin1String("null"));
                    if (isArray) {
                        bool okIdx = false;
                        const int idx = mName.toInt(&okIdx);
                        if (okIdx) entries.append(QJsonObject{{QStringLiteral("index"), idx}, {QStringLiteral("value"), m.value(QStringLiteral("value"))}});
                    }
                    QJsonObject row{
                        {QStringLiteral("name"), mName}, {QStringLiteral("kind"), QStringLiteral("field")},
                        {QStringLiteral("type"), mType}, {QStringLiteral("readable"), true},
                        {QStringLiteral("writable"), writable}, {QStringLiteral("value"), m.value(QStringLiteral("value"))}
                    };
                    if (!writable && !m.value(QStringLiteral("path")).toString().isEmpty()) row[QStringLiteral("objectId")] = m.value(QStringLiteral("path")).toString();
                    members.append(row);
                }
                adapted = QJsonObject{
                    {QStringLiteral("type"), raw.value(QStringLiteral("type")).toString(QStringLiteral("object"))},
                    {QStringLiteral("path"), raw.value(QStringLiteral("path"))},
                    {QStringLiteral("members"), members}, {QStringLiteral("entries"), entries}, {QStringLiteral("methods"), QJsonArray{}}
                };
            } else if (path == QLatin1String("/objects/read")) {
                if (!raw.value(QStringLiteral("exists")).toBool(true)) {
                    if (callbacks.onEnvelope) callbacks.onEnvelope(reqId, path, QJsonObject{{QStringLiteral("state"), QStringLiteral("not-executed")}, {QStringLiteral("error"), QStringLiteral("member-not-found")}});
                    return;
                }
                adapted = makeScriptTypedValue(raw.value(QStringLiteral("value")), raw.value(QStringLiteral("type")).toString());
                adapted[QStringLiteral("snapshotId")] = raw.value(QStringLiteral("path")).toString();
                adapted[QStringLiteral("path")] = raw.value(QStringLiteral("path")).toString();
                adapted[QStringLiteral("frozen")] = raw.value(QStringLiteral("frozen")).toBool();
            } else if (path == QLatin1String("/objects/write")) {
                const bool verified = raw.value(QStringLiteral("verified")).toBool(true);
                envState = verified ? QStringLiteral("verified") : QStringLiteral("executed-unverified");
                adapted = QJsonObject{
                    {QStringLiteral("path"), raw.value(QStringLiteral("path"))},
                    {QStringLiteral("target"), makeScriptTypedValue(computedWriteTarget)},
                    {QStringLiteral("after"), makeScriptTypedValue(raw.value(QStringLiteral("value")))},
                    {QStringLiteral("verified"), verified}
                };
            } else if (path == QLatin1String("/mosaic/candidates")) {
                QJsonArray cands;
                for (const QJsonValue &item : raw.value(QStringLiteral("candidates")).toArray()) {
                    QJsonObject c = item.toObject();
                    c[QStringLiteral("objectId")] = c.value(QStringLiteral("id")).toString();
                    cands.append(c);
                }
                adapted = QJsonObject{{QStringLiteral("adapter"), raw.value(QStringLiteral("adapter"))},
                                      {QStringLiteral("candidates"), cands}, {QStringLiteral("total"), cands.size()}};
            } else if (path == QLatin1String("/mosaic/apply") || path == QLatin1String("/mosaic/revert")) {
                const bool isRevert = (path == QLatin1String("/mosaic/revert")) || capturedArgs.value(QStringLiteral("revert")).toBool();
                const int affected = raw.value(QStringLiteral("affectedCount")).toInt();
                adapted = raw;
                adapted[QStringLiteral("applied")] = affected;
                auto isAlreadyInTarget = [](const QJsonObject &obj) -> bool {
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
                };
                if (!isRevert && affected == 0) {
                    if (isAlreadyInTarget(raw)) {
                        adapted[QStringLiteral("alreadyInTargetState")] = true;
                        adapted[QStringLiteral("state")] = QStringLiteral("verified");
                        envState = QStringLiteral("verified");
                    } else {
                        QString firstErr;
                        for (const QJsonValue &rv : raw.value(QStringLiteral("results")).toArray()) {
                            const QJsonObject ro = rv.toObject();
                            if (!ro.value(QStringLiteral("ok")).toBool(true)) {
                                firstErr = ro.value(QStringLiteral("error")).toString();
                                if (!firstErr.isEmpty()) break;
                            }
                        }
                        adapted[QStringLiteral("state")] = QStringLiteral("not-executed");
                        adapted[QStringLiteral("error")] = firstErr.isEmpty() ? QStringLiteral("no-mosaic-affected") : firstErr;
                        envState = QStringLiteral("not-executed");
                    }
                } else {
                    adapted[QStringLiteral("state")] = QStringLiteral("verified");
                    envState = QStringLiteral("verified");
                }
            } else if (path == QLatin1String("/cheats/apply")) {
                const QJsonArray appliedArr = raw.value(QStringLiteral("applied")).toArray();
                const QJsonArray errorsArr = raw.value(QStringLiteral("errors")).toArray();
                adapted = raw;
                adapted[QStringLiteral("appliedCount")] = appliedArr.size();
                adapted[QStringLiteral("failed")] = errorsArr.size();
                const bool nothingApplied = appliedArr.isEmpty();
                adapted[QStringLiteral("state")] = nothingApplied ? QStringLiteral("not-executed") : QStringLiteral("verified");
                if (nothingApplied && !errorsArr.isEmpty()) {
                    adapted[QStringLiteral("error")] = errorsArr.first().toObject().value(QStringLiteral("error")).toString(QStringLiteral("all-actions-failed"));
                }
                envState = adapted.value(QStringLiteral("state")).toString();
            } else if (path == QLatin1String("/time/scale")) {
                adapted = raw;
                adapted[QStringLiteral("state")] = QStringLiteral("verified");
                envState = QStringLiteral("verified");
            } else {
                adapted = raw;
            }

            if (callbacks.onEnvelope) {
                callbacks.onEnvelope(reqId, path, QJsonObject{{QStringLiteral("state"), envState}, {QStringLiteral("result"), adapted}});
            }
        };

        const QString issuedId = m_bridge->invoke(
            action, QByteArrayLiteral("POST"), cdpArgs,
            [invokeState, dispatchEnv](const agt::spi::BridgeRpcEnvelope &env) {
                if (!invokeState->returned) {
                    invokeState->inlineFired = true;
                    invokeState->inlineEnv = env;
                    return;
                }
                dispatchEnv(env);
            });
        invokeState->returned = true;
        invokeState->reqId = issuedId;
        if (callbacks.onRequestIssued) callbacks.onRequestIssued(issuedId);
        if (issuedId.isEmpty()) {
            if (callbacks.onFail) callbacks.onFail(QStringLiteral("session-disconnected"), QStringLiteral("failed"));
            return;
        }
        if (invokeState->inlineFired) {
            dispatchEnv(invokeState->inlineEnv);
        }
    }

private:
    QPointer<agt::spi::IGameBridge> m_bridge;
};

} // namespace

std::unique_ptr<IAgentGameBackend> createWebCdpGameBackend(agt::spi::IGameBridge *bridge)
{
    return std::make_unique<WebCdpGameBackend>(bridge);
}

} // namespace agt::agent::detail
