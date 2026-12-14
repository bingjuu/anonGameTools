#include "detail/AgentBackendImpls.h"
#include "detail/UnityAgentControllerInternal.h"

using namespace unity_agent_detail;

void UnityAgentController::sendBridge(const QString &path, const QJsonObject &args, const QString &stage)
{
    if (!sameSession()) { fail("session-changed"); return; }
    if (!m_turnBackend) { fail("session-disconnected"); return; }
    sendBridgeWithBackend(*m_turnBackend, path, args, stage);
}

void UnityAgentController::sendBridgeWithBackend(agt::agent::IAgentGameBackend &backend,
                                                 const QString &path,
                                                 const QJsonObject &args,
                                                 const QString &stage)
{
    agt::agent::BackendDispatchCallbacks callbacks;
    const quint64 gen = m_generation;
    QPointer<UnityAgentController> self(this);
    callbacks.onStageStarted = [this](const QString &st, const QString &ctrlState) {
        m_stage = st;
        setState(ctrlState);
    };
    callbacks.onRequestIssued = [this](const QString &id) {
        m_bridgeId = id;
    };
    callbacks.isStillCurrent = [self, gen](const QString &reqId) {
        return self && gen == self->m_generation && reqId == self->m_bridgeId && self->active();
    };
    callbacks.isSameSession = [self]() {
        return self && self->sameSession();
    };
    callbacks.onEnvelope = [self](const QString &reqId, const QString &p, const QJsonObject &env) {
        if (self) self->handleBridge(reqId, p, env);
    };
    callbacks.onFail = [self](const QString &reason, const QString &st) {
        if (self) {
            self->m_bridgeId.clear();
            self->fail(reason, st);
        }
    };
    callbacks.onToolError = [self](const QString &err, const QString &exec, const QJsonObject &extra) {
        if (self) self->toolError(err, exec, extra);
    };
    backend.dispatch(path, args, stage, m_requestCaps, m_evidence, callbacks);
}

namespace agt::agent::detail {

namespace {

class RenPyGameBackend final : public IAgentGameBackend
{
public:
    explicit RenPyGameBackend(agt::spi::IGameBridge *bridge)
        : m_bridge(bridge) {}

    GameBackendKind kind() const override { return GameBackendKind::RenPy; }
    QString backendKey() const override { return QStringLiteral("renpy"); }

    bool isConnected() const override
    {
        return m_bridge && m_bridge->bridgeKey() == QLatin1String("renpy") && m_bridge->isConnected();
    }

    bool matchesSession(const GameSession &session) const override
    {
        return isConnected() && m_bridge->session().port == session.port;
    }

    QJsonObject normalizeCapabilities(const QJsonObject &rawCaps) const override
    {
        return normalizeBackendCapabilities(GameBackendKind::RenPy, rawCaps);
    }

    void cancelPending(const QString &requestId) override
    {
        if (m_bridge && !requestId.isEmpty()) m_bridge->cancelRequest(requestId);
    }

    void dispatch(const QString &path,
                  const QJsonObject &args,
                  const QString &stage,
                  const QJsonObject &,
                  const QJsonObject &,
                  const BackendDispatchCallbacks &callbacks) override
    {
        if (!isConnected()) {
            const bool uncertain = (stage == QLatin1String("write") || stage == QLatin1String("verify")
                                    || stage == QLatin1String("mosaic-apply") || stage == QLatin1String("cheats-apply")
                                    || stage == QLatin1String("command"));
            if (callbacks.onFail) callbacks.onFail(QStringLiteral("session-disconnected"), uncertain ? QStringLiteral("unknown") : QStringLiteral("failed"));
            return;
        }

        QString method = QStringLiteral("POST");
        QString renpyPath;
        QJsonObject renpyBody;

        if (path == QLatin1String("/capabilities")) {
            method = QStringLiteral("GET");
            renpyPath = QStringLiteral("/capabilities");
        } else if (path == QLatin1String("/stats/find")) {
            renpyPath = QStringLiteral("/stats/find");
            if (!args.value(QStringLiteral("category")).toString().isEmpty()) renpyBody[QStringLiteral("category")] = args.value(QStringLiteral("category"));
            if (!args.value(QStringLiteral("query")).toString().isEmpty()) renpyBody[QStringLiteral("query")] = args.value(QStringLiteral("query"));
            if (args.contains(QStringLiteral("currentValue")) && !args.value(QStringLiteral("currentValue")).isNull()) {
                const QString curText = args.value(QStringLiteral("currentValue")).toVariant().toString().trimmed();
                if (!curText.isEmpty()) renpyBody[QStringLiteral("currentValue")] = parseScriptLiteralValue(curText);
            }
            if (!args.value(QStringLiteral("previousSearchId")).toString().isEmpty()) {
                renpyBody[QStringLiteral("previousSearchId")] = args.value(QStringLiteral("previousSearchId"));
            }
            renpyBody[QStringLiteral("maxResults")] = args.value(QStringLiteral("limit")).toInt(50);
        } else if (path == QLatin1String("/values/search")) {
            renpyPath = QStringLiteral("/values/search");
            renpyBody[QStringLiteral("value")] = parseScriptLiteralValue(args.value(QStringLiteral("text")).toString());
            if (!args.value(QStringLiteral("searchId")).toString().isEmpty()) {
                renpyBody[QStringLiteral("previousSearchId")] = args.value(QStringLiteral("searchId"));
            }
            renpyBody[QStringLiteral("maxResults")] = args.value(QStringLiteral("limit")).toInt(100);
        } else if (path == QLatin1String("/objects/inspect")) {
            renpyPath = QStringLiteral("/objects/inspect");
            QString objPath = args.value(QStringLiteral("objectId")).toString().trimmed();
            if (objPath.isEmpty() || objPath == QLatin1String("window")) objPath = QStringLiteral("store");
            renpyBody[QStringLiteral("path")] = objPath;
        } else if (path == QLatin1String("/objects/read")) {
            renpyPath = QStringLiteral("/members/read");
            renpyBody[QStringLiteral("path")] = joinScriptPath(
                args.value(QStringLiteral("objectId")).toString(),
                args.value(QStringLiteral("member")).toString(),
                args.value(QStringLiteral("path")).toArray());
        } else if (path == QLatin1String("/objects/write")) {
            renpyPath = QStringLiteral("/members/write");
            renpyBody[QStringLiteral("path")] = joinScriptPath(
                args.value(QStringLiteral("objectId")).toString(),
                args.value(QStringLiteral("member")).toString(),
                args.value(QStringLiteral("path")).toArray());
            renpyBody[QStringLiteral("mode")] = args.value(QStringLiteral("operation")).toString(QStringLiteral("set"));
            renpyBody[QStringLiteral("value")] = parseTypedWriteValue(args.value(QStringLiteral("value")).toObject());
        } else if (path == QLatin1String("/progression/inspect")) {
            renpyPath = QStringLiteral("/progression/inspect");
        } else if (path == QLatin1String("/cheats/apply")) {
            renpyPath = QStringLiteral("/cheats/apply");
            QJsonArray ops, unfreezeArr;
            bool unfreezeAll = false;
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
                    ops.append(QJsonObject{
                        {QStringLiteral("path"), fullPath},
                        {QStringLiteral("mode"), act.value(QStringLiteral("operation")).toString(QStringLiteral("set"))},
                        {QStringLiteral("value"), v}
                    });
                } else if (t == QLatin1String("freeze")) {
                    const QJsonValue v = act.value(QStringLiteral("value")).isObject()
                        ? parseTypedWriteValue(act.value(QStringLiteral("value")).toObject())
                        : act.value(QStringLiteral("value"));
                    ops.append(QJsonObject{
                        {QStringLiteral("path"), fullPath}, {QStringLiteral("mode"), QStringLiteral("set")},
                        {QStringLiteral("value"), v}, {QStringLiteral("freeze"), true}
                    });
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
                } else {
                    if (callbacks.onToolError) {
                        callbacks.onToolError(QStringLiteral("unsupported-cheat-action"), QStringLiteral("not-executed"), QJsonObject{
                            {QStringLiteral("actionType"), t}, {QStringLiteral("backend"), QStringLiteral("renpy")}
                        });
                    }
                    return;
                }
            }
            if (!ops.isEmpty()) renpyBody[QStringLiteral("operations")] = ops;
            if (!unfreezeArr.isEmpty()) renpyBody[QStringLiteral("unfreeze")] = unfreezeArr;
            if (unfreezeAll) renpyBody[QStringLiteral("unfreezeAll")] = true;
            if (renpyBody.isEmpty()) {
                if (callbacks.onToolError) callbacks.onToolError(QStringLiteral("unsupported-cheat-action"), QStringLiteral("not-executed"), {});
                return;
            }
        } else if (path == QLatin1String("/mosaic/candidates")) {
            renpyPath = QStringLiteral("/mosaic/candidates");
        } else if (path == QLatin1String("/mosaic/apply") || path == QLatin1String("/mosaic/revert")) {
            renpyPath = QStringLiteral("/mosaic/apply");
            const bool isRevert = (path == QLatin1String("/mosaic/revert")) || args.value(QStringLiteral("revert")).toBool();
            if (isRevert) {
                renpyBody[QStringLiteral("action")] = QStringLiteral("restore");
            } else {
                auto resolveRenPySwitchPath = [](const QJsonObject &a) -> QString {
                    const QString oid = a.value(QStringLiteral("objectId")).toString().trimmed();
                    const QString mem = a.value(QStringLiteral("member")).toString().trimmed();
                    if (mem.isEmpty()) return oid;
                    if (oid.isEmpty()) return mem;
                    if (oid == mem || oid.endsWith(QLatin1Char('.') + mem)) return oid;
                    return joinScriptPath(oid, mem, QJsonArray{});
                };
                const QJsonArray rawActions = args.value(QStringLiteral("actions")).toArray();
                bool hasSwitchMode = false;
                for (const QJsonValue &item : rawActions) {
                    const QString m = item.toObject().value(QStringLiteral("mode")).toString().trimmed().toLower();
                    if (m == QLatin1String("set-switch") || m == QLatin1String("set-var")) { hasSwitchMode = true; break; }
                }
                if (rawActions.size() > 1 || hasSwitchMode) {
                    QJsonArray batchActions;
                    for (const QJsonValue &item : rawActions) {
                        const QJsonObject a = item.toObject();
                        const QString m = a.value(QStringLiteral("mode")).toString().trimmed().toLower();
                        if (m == QLatin1String("set-switch") || m == QLatin1String("set-var")) {
                            QJsonObject sub{{QStringLiteral("action"), QStringLiteral("set-switch")}, {QStringLiteral("path"), resolveRenPySwitchPath(a)}};
                            if (a.contains(QStringLiteral("value"))) sub[QStringLiteral("value")] = parseScriptLiteralValue(a.value(QStringLiteral("value")).toVariant().toString());
                            batchActions.append(sub);
                        } else {
                            batchActions.append(QJsonObject{{QStringLiteral("action"), QStringLiteral("hide")}, {QStringLiteral("id"), a.value(QStringLiteral("objectId")).toString()}});
                        }
                    }
                    renpyBody[QStringLiteral("actions")] = batchActions;
                } else {
                    renpyBody[QStringLiteral("action")] = QStringLiteral("hide");
                    QJsonArray ids;
                    for (const QJsonValue &item : rawActions) {
                        const QString oid = item.toObject().value(QStringLiteral("objectId")).toString();
                        if (!oid.isEmpty()) ids.append(oid);
                    }
                    if (!ids.isEmpty()) renpyBody[QStringLiteral("ids")] = ids;
                }
            }
        } else if (path == QLatin1String("/time/scale")) {
            renpyPath = QStringLiteral("/speed/set");
            renpyBody[QStringLiteral("multiplier")] = args.value(QStringLiteral("multiplier")).toDouble(1.0);
        } else if (path == QLatin1String("/database/summary")) {
            method = QStringLiteral("GET");
            QUrlQuery q;
            const QString mode = args.value(QStringLiteral("mode")).toString(QStringLiteral("summary")).trimmed();
            if (!mode.isEmpty()) q.addQueryItem(QStringLiteral("mode"), mode);
            const QString kw = args.value(QStringLiteral("query")).toString().trimmed();
            if (!kw.isEmpty()) q.addQueryItem(QStringLiteral("query"), kw);
            const QString cat = args.value(QStringLiteral("category")).toString().trimmed();
            if (!cat.isEmpty()) q.addQueryItem(QStringLiteral("category"), cat);
            if (args.contains(QStringLiteral("limit"))) {
                q.addQueryItem(QStringLiteral("limit"), QString::number(qBound(1, args.value(QStringLiteral("limit")).toInt(30), 100)));
            }
            QString qs = q.toString(QUrl::FullyEncoded);
            qs.replace(QLatin1Char('+'), QStringLiteral("%2B"));
            renpyPath = qs.isEmpty() ? QStringLiteral("/database/summary") : (QStringLiteral("/database/summary?") + qs);
        } else {
            if (callbacks.onToolError) callbacks.onToolError(QStringLiteral("unsupported-renpy-route"), QStringLiteral("not-executed"), {});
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
        auto dispatchEnv = [invokeState, path, stage, capturedArgs, callbacks](const agt::spi::BridgeRpcEnvelope &env) {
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
                    if (callbacks.onFail) callbacks.onFail(err.isEmpty() ? QStringLiteral("renpy-bridge-error") : err, QStringLiteral("unknown"));
                    return;
                }
                if (callbacks.onEnvelope) {
                    callbacks.onEnvelope(reqId, path, QJsonObject{{QStringLiteral("state"), QStringLiteral("not-executed")},
                                                                  {QStringLiteral("error"), err.isEmpty() ? QStringLiteral("renpy-bridge-error") : err}});
                }
                return;
            }

            const QJsonObject &raw = env.result;
            QJsonObject adapted;
            QString envState = QStringLiteral("completed");

            if (path == QLatin1String("/capabilities")) {
                adapted = normalizeBackendCapabilities(GameBackendKind::RenPy, raw);
            } else if (path == QLatin1String("/stats/find")) {
                const QJsonArray cands = adaptScriptCandidates(raw.value(QStringLiteral("matches")).toArray(), QStringLiteral("renpy"), false);
                adapted = QJsonObject{{QStringLiteral("searchId"), raw.value(QStringLiteral("searchId"))},
                                      {QStringLiteral("totalMatched"), raw.value(QStringLiteral("total")).toInt(cands.size())},
                                      {QStringLiteral("candidates"), cands}};
            } else if (path == QLatin1String("/values/search")) {
                const QJsonArray cands = adaptScriptCandidates(raw.value(QStringLiteral("matches")).toArray(), QStringLiteral("renpy"), true);
                adapted = QJsonObject{{QStringLiteral("searchId"), raw.value(QStringLiteral("searchId"))},
                                      {QStringLiteral("total"), raw.value(QStringLiteral("total")).toInt(cands.size())},
                                      {QStringLiteral("candidates"), cands}};
            } else if (path == QLatin1String("/objects/inspect")) {
                QJsonArray members, entries;
                const QString rawType = raw.value(QStringLiteral("type")).toString();
                const bool isList = (rawType == QLatin1String("list"));
                const bool isDict = (rawType == QLatin1String("dict"));
                for (const QJsonValue &item : raw.value(QStringLiteral("entries")).toArray()) {
                    const QJsonObject e = item.toObject();
                    const QString eName = e.value(QStringLiteral("name")).toString();
                    const QString eType = e.value(QStringLiteral("type")).toString();
                    const bool writable = (eType == QLatin1String("int") || eType == QLatin1String("float")
                                           || eType == QLatin1String("bool") || eType == QLatin1String("str")
                                           || eType == QLatin1String("null"));
                    if (isList && eName.startsWith(QLatin1Char('[')) && eName.endsWith(QLatin1Char(']'))) {
                        bool okIdx = false;
                        const int idx = eName.mid(1, eName.size() - 2).toInt(&okIdx);
                        if (okIdx) entries.append(QJsonObject{{QStringLiteral("index"), idx}, {QStringLiteral("value"), e.value(QStringLiteral("value"))}});
                    } else if (isDict) {
                        entries.append(QJsonObject{{QStringLiteral("key"), eName}, {QStringLiteral("value"), e.value(QStringLiteral("value"))}});
                    }
                    QJsonObject row{
                        {QStringLiteral("name"), eName}, {QStringLiteral("kind"), QStringLiteral("field")},
                        {QStringLiteral("type"), eType}, {QStringLiteral("readable"), true},
                        {QStringLiteral("writable"), writable}, {QStringLiteral("value"), e.value(QStringLiteral("value"))}
                    };
                    if (!writable && !e.value(QStringLiteral("path")).toString().isEmpty()) row[QStringLiteral("objectId")] = e.value(QStringLiteral("path")).toString();
                    members.append(row);
                }
                adapted = QJsonObject{
                    {QStringLiteral("type"), raw.value(QStringLiteral("type")).toString(QStringLiteral("store"))},
                    {QStringLiteral("path"), raw.value(QStringLiteral("path"))},
                    {QStringLiteral("members"), members}, {QStringLiteral("entries"), entries}, {QStringLiteral("methods"), QJsonArray{}}
                };
            } else if (path == QLatin1String("/objects/read")) {
                adapted = makeScriptTypedValue(raw.value(QStringLiteral("value")), raw.value(QStringLiteral("type")).toString());
                adapted[QStringLiteral("snapshotId")] = raw.value(QStringLiteral("path")).toString();
                adapted[QStringLiteral("path")] = raw.value(QStringLiteral("path")).toString();
                adapted[QStringLiteral("frozen")] = raw.value(QStringLiteral("frozen")).toBool();
            } else if (path == QLatin1String("/objects/write")) {
                const bool verified = raw.value(QStringLiteral("verified")).toBool(true);
                envState = verified ? QStringLiteral("verified") : QStringLiteral("executed-unverified");
                adapted = QJsonObject{
                    {QStringLiteral("path"), raw.value(QStringLiteral("path"))},
                    {QStringLiteral("target"), makeScriptTypedValue(raw.value(QStringLiteral("target")))},
                    {QStringLiteral("after"), makeScriptTypedValue(raw.value(QStringLiteral("after")))},
                    {QStringLiteral("verified"), verified}
                };
            } else if (path == QLatin1String("/mosaic/candidates")) {
                QJsonArray cands;
                for (const QJsonValue &item : raw.value(QStringLiteral("candidates")).toArray()) {
                    QJsonObject c = item.toObject();
                    c[QStringLiteral("objectId")] = c.value(QStringLiteral("id")).toString();
                    cands.append(c);
                }
                adapted = QJsonObject{{QStringLiteral("candidates"), cands}, {QStringLiteral("total"), cands.size()}};
            } else if (path == QLatin1String("/mosaic/apply") || path == QLatin1String("/mosaic/revert")) {
                const bool isRevert = (path == QLatin1String("/mosaic/revert")) || capturedArgs.value(QStringLiteral("revert")).toBool();
                adapted = raw;
                const int appliedCount = raw.contains(QStringLiteral("affectedCount"))
                    ? raw.value(QStringLiteral("affectedCount")).toInt()
                    : (raw.value(QStringLiteral("hiddenCount")).toInt()
                       + raw.value(QStringLiteral("restoredCount")).toInt()
                       + raw.value(QStringLiteral("toggledCount")).toInt());
                adapted[QStringLiteral("applied")] = appliedCount;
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
                if (!isRevert && appliedCount == 0) {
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
            } else if (path == QLatin1String("/time/scale")) {
                adapted = raw;
                adapted[QStringLiteral("multiplier")] = raw.value(QStringLiteral("multiplier")).toDouble(raw.value(QStringLiteral("scale")).toDouble(1.0));
                adapted[QStringLiteral("state")] = QStringLiteral("verified");
                envState = QStringLiteral("verified");
            } else if (path == QLatin1String("/cheats/apply")) {
                const QJsonArray appliedArr = raw.value(QStringLiteral("applied")).toArray();
                const QJsonArray errorsArr = raw.value(QStringLiteral("errors")).toArray();
                const int count = raw.value(QStringLiteral("count")).toInt(appliedArr.size());
                const bool nothingApplied = (count == 0 && appliedArr.isEmpty());
                adapted = raw;
                adapted[QStringLiteral("appliedCount")] = appliedArr.size();
                adapted[QStringLiteral("failed")] = errorsArr.size();
                adapted[QStringLiteral("state")] = nothingApplied ? QStringLiteral("not-executed") : QStringLiteral("verified");
                if (nothingApplied && !errorsArr.isEmpty()) {
                    adapted[QStringLiteral("error")] = errorsArr.first().toObject().value(QStringLiteral("error")).toString(QStringLiteral("all-actions-failed"));
                }
                envState = adapted.value(QStringLiteral("state")).toString();
            } else {
                adapted = raw;
            }

            if (callbacks.onEnvelope) {
                callbacks.onEnvelope(reqId, path, QJsonObject{{QStringLiteral("state"), envState}, {QStringLiteral("result"), adapted}});
            }
        };

        const QString issuedId = m_bridge->invoke(
            renpyPath, method.toUtf8(), renpyBody,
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

std::unique_ptr<IAgentGameBackend> createRenPyGameBackend(agt::spi::IGameBridge *bridge)
{
    return std::make_unique<RenPyGameBackend>(bridge);
}

} // namespace agt::agent::detail
