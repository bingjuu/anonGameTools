#pragma once

#include "agent/AgentContext.h"
#include "agent/IAgentGameBackend.h"
#include "agent/IToolMiddleware.h"
#include "agent/ToolRegistry.h"
#include "agent/ToolSpec.h"
#include "agent/UnityAgentController.h"
#include "bridge_spi/UnityValue.h"
#include "deployment/Deployment.h"
#include "foundation/ConfigManager.h"
#include "foundation/LogManager.h"
#include "gamedata/GameDataIndex.h"
#include "gamedata/GameHostInspector.h"
#include "llm/LlmApi.h"
#include "memory/MemoryCodePatcher.h"

#include <QDir>
#include <QJsonDocument>
#include <QMap>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QTextDocumentFragment>
#include <QTimer>
#include <QUrlQuery>
#include <QUuid>
#include <QtConcurrent/QtConcurrentRun>
#include <cmath>

namespace unity_agent_detail {

QString shortTypeName(const QString &type);
QString pagedKey(const QString &tool, const QJsonObject &args);
QString questionExample(int lang);
QString actionableHint(const QString &error, const QString &tool, int lang);
QString errorIn(const QJsonObject &envelope);

// Web CDP / Ren'Py script path & value adapters (shared single owner)
bool isSimpleIdent(const QString &s);
void splitScriptPath(const QString &fullPath, QString *objectIdOut, QJsonArray *pathOut);
QString appendScriptStep(const QString &base, const QJsonValue &step);
QString joinScriptPath(const QString &objectId, const QString &member, const QJsonArray &pathArr);
QJsonValue parseScriptLiteralValue(const QString &rawText);
QJsonValue parseTypedWriteValue(const QJsonObject &valObj);
QJsonObject makeScriptTypedValue(const QJsonValue &val, const QString &typeHint = QString());
bool isTransportFailureCode(const QString &err);
QJsonArray adaptScriptCandidates(const QJsonArray &matches, const QString &runtimeTag, bool isValuesSearch);

} // namespace unity_agent_detail

namespace agt::agent::detail {

struct ControllerAccess {
    static void execQueryGameDatabase(UnityAgentController *c) { c->execQueryGameDatabase(); }
    static void execCaptureGameScreenshot(UnityAgentController *c) { c->execCaptureGameScreenshot(); }
    static void execInspectGameCode(UnityAgentController *c) { c->execInspectGameCode(); }
    static void execReadRunLog(UnityAgentController *c) { c->execReadRunLog(); }
    static void execGetCapabilities(UnityAgentController *c) { c->execGetCapabilities(); }
    static void execWriteMember(UnityAgentController *c) { c->execWriteMember(); }
    static void execDemosaicConfig(UnityAgentController *c, bool isSet) { c->execDemosaicConfig(isSet); }
    static void execSetDemosaicModules(UnityAgentController *c) { c->execSetDemosaicModules(); }
    static void execInspectDemosaicScene(UnityAgentController *c) { c->execInspectDemosaicScene(); }
    static void execApplyDemosaicLive(UnityAgentController *c) { c->execApplyDemosaicLive(); }
    static void execApplyGameCheats(UnityAgentController *c) { c->execApplyGameCheats(); }
    static void execBridgeRoutedTool(UnityAgentController *c, const QString &name, const QString &route) { c->execBridgeRoutedTool(name, route); }
    static void execMemAttachGame(UnityAgentController *c) { c->execMemAttachGame(); }
    static void execMemLocateValue(UnityAgentController *c) { c->execMemLocateValue(); }
    static void execMemInspectMemory(UnityAgentController *c) { c->execMemInspectMemory(); }
    static void execMemApplyValueCheat(UnityAgentController *c) { c->execMemApplyValueCheat(); }
    static void execMemAnalyzeValueWriter(UnityAgentController *c) { c->execMemAnalyzeValueWriter(); }
    static void execMemApplyCodePatch(UnityAgentController *c) { c->execMemApplyCodePatch(); }

    static void confirmWriteMember(UnityAgentController *c) { c->sendBridge(QStringLiteral("/objects/write"), c->m_writeArguments, QStringLiteral("write")); }
    static void confirmSetDemosaicModules(UnityAgentController *c) { c->saveDemosaicModules(); }
    static void confirmSetDemosaicConfig(UnityAgentController *c) { c->applyDemosaicConfig(); }
    static void confirmApplyDemosaicLive(UnityAgentController *c)
    {
        const bool revert = c->m_arguments.value(QStringLiteral("revert")).toBool();
        c->sendBridge(revert ? QStringLiteral("/mosaic/revert") : QStringLiteral("/mosaic/apply"),
                      c->m_arguments, revert ? QStringLiteral("command") : QStringLiteral("mosaic-apply"));
    }
    static void confirmApplyGameCheats(UnityAgentController *c) { c->sendBridge(QStringLiteral("/cheats/apply"), c->m_arguments, QStringLiteral("cheats-apply")); }
    static void confirmMemApplyValueCheat(UnityAgentController *c) { c->m_stage = QStringLiteral("command"); c->setState(QStringLiteral("writing")); c->applyMemoryCheat(); }
    static void confirmMemApplyCodePatch(UnityAgentController *c) { c->m_stage = QStringLiteral("command"); c->setState(QStringLiteral("writing")); c->applyMemoryCodePatch(); }
    static void confirmAppTool(UnityAgentController *c, const QString &tool) { c->m_stage = QStringLiteral("command"); c->setState(QStringLiteral("reading")); c->applyAppTool(tool); }
    static void confirmSetGameSpeed(UnityAgentController *c)
    {
        if (c->turnBackendKind() == GameBackendKind::None) {
            confirmAppTool(c, QStringLiteral("set_game_speed"));
        } else {
            c->sendBridge(QStringLiteral("/time/scale"), c->m_arguments, QStringLiteral("command"));
        }
    }
    static void confirmBridgeRoute(UnityAgentController *c, const QString &route, const QString &stage)
    {
        c->sendBridge(route, c->m_arguments, stage);
    }

    static void execAskUser(UnityAgentController *c, const QJsonObject &args)
    {
        const auto question = args.value(QStringLiteral("question")).toString().trimmed();
        if (question.isEmpty()) { c->toolError(QStringLiteral("question-required")); return; }
        c->m_mwState.roundReset = 2;
        c->setState(QStringLiteral("awaiting-question"));
        emit c->questionRequired(question);
    }

    static void execRequestKeyInput(UnityAgentController *c, const QJsonObject &args)
    {
        c->m_pendingConfirmation = QJsonObject{
            {QStringLiteral("tool"), QStringLiteral("request_key_input")},
            {QStringLiteral("target"), args.value(QStringLiteral("target"))},
            {QStringLiteral("reason"), args.value(QStringLiteral("reason"))},
            {QStringLiteral("input"), QStringLiteral("password")}
        };
        c->m_mwState.pendingKey.clear();
        c->clearRepliedKey();
        c->m_stage = QStringLiteral("confirm");
        c->m_mwState.roundReset = 2;
        c->setState(QStringLiteral("awaiting-key-input"));
        c->emitConfirmationSummary(c->m_pendingConfirmation);
    }

    static void execGetAppState(UnityAgentController *c)
    {
        c->completeTool(c->m_appHostBackend.state());
    }

    static void execAppToolWithOptionalConfirm(UnityAgentController *c, const QString &name, bool needsConfirm)
    {
        if (needsConfirm) {
            if (!c->isRepliedAuthorized(name, c->m_arguments)) {
                c->requestConfirmation(name == QLatin1String("launch_game")
                    ? QJsonObject{{QStringLiteral("tool"), name}, {QStringLiteral("game"), c->m_appState.value(QStringLiteral("game")).toObject().value(QStringLiteral("name"))}}
                    : QJsonObject{{QStringLiteral("tool"), name}, {QStringLiteral("changes"), SecretMaskingMiddleware::maskSecrets(c->m_arguments.value(QStringLiteral("changes")))}});
                return;
            }
            c->clearRepliedKey();
        }
        c->applyAppTool(name);
    }
};

} // namespace agt::agent::detail
