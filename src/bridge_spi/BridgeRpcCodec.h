// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QString>

namespace agt::spi {

bool isSimpleScriptIdent(const QString &s);
void splitScriptPath(const QString &fullPath, QString *objectIdOut, QJsonArray *pathOut);
QString appendScriptStep(const QString &base, const QJsonValue &step);
QString joinScriptPath(const QString &objectId, const QString &member, const QJsonArray &pathArr);
QJsonValue parseScriptLiteralValue(const QString &rawText);
QJsonValue parseTypedWriteValue(const QJsonObject &valObj);
QJsonObject makeScriptTypedValue(const QJsonValue &val, const QString &typeHint = QString());
bool isTransportFailureCode(const QString &err);
QJsonArray adaptScriptCandidates(const QJsonArray &matches, const QString &runtimeTag, bool isValuesSearch);
bool isAlreadyInTargetState(const QJsonObject &obj);
QString firstFailedResultError(const QJsonObject &obj);
QJsonObject normalizeScriptBridgeCapabilities(const QString &runtimeKey, const QJsonObject &rawCaps);
struct ScriptStatPageResult {
    QJsonArray candidates;
    QJsonObject pageInfo;
    int totalMatched = 0;
};

ScriptStatPageResult pageScriptStatCandidates(const QJsonArray &allCands,
                                              int cursorOffset,
                                              int pageSize,
                                              bool offsetApplied,
                                              int rawTotal,
                                              bool rawTruncated);

QJsonObject adaptScriptMosaicInspect(const QJsonObject &raw,
                                     const QJsonObject &originalArgs,
                                     bool includeAdapterField);

} // namespace agt::spi
