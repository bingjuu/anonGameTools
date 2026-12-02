#pragma once

#include "UnityAgentController.h"
#include "AgentContext.h"
#include "ConfigManager.h"
#include "Deployment.h"
#include "GameDataIndex.h"
#include "GameHostInspector.h"
#include "LlmApi.h"
#include "LogManager.h"
#include "MemoryCodePatcher.h"
#include "RenPyBridge.h"
#include "UnityValue.h"
#include "WebCdpBridge.h"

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
QString routeFor(const QString &tool);
QString pagedKey(const QString &tool, const QJsonObject &args);
QString questionExample(int lang);
QString actionableHint(const QString &error, const QString &tool, int lang);
QString errorIn(const QJsonObject &envelope);
QJsonValue maskSecrets(const QJsonValue &value);
QJsonArray boundedForModel(const QStringList &lines, const QString &label);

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
