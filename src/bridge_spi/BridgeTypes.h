// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <QJsonObject>
#include <QString>
#include <QtGlobal>

struct GameSession
{
    QString sessionId;
    qint64 pid = 0;
    QString runtime;
    quint16 port = 0;
    QString token;
};

struct CheatResponse
{
    QString sessionId;
    qint64 pid = 0;
    QString runtime;
    QString requestId;
    QString state;
    QJsonObject result;
};
