#pragma once
// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0
// Internal shared helpers between TranslationServer.cpp and TranslationServer_Model.cpp.

#include "TranslationServer.h"

#include <QElapsedTimer>
#include <QNetworkAccessManager>

#include <memory>

namespace ts_detail {

struct WorkerHttpSlot {
    std::unique_ptr<QNetworkAccessManager> nam;
    quint64 proxyEpoch = 0;
    QElapsedTimer idleTimer;
};

void            setCurrentWorkerHttpSlot(WorkerHttpSlot *slot);
WorkerHttpSlot *currentWorkerHttpSlot();
QString         statusLine(int language, const char *color, const QString &english, const QString &chinese);

} // namespace ts_detail
