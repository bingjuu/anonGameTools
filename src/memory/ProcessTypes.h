// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <QJsonValue>
#include <QList>
#include <QRegularExpression>
#include <QString>
#include <QtGlobal>

#include <cmath>

namespace agt::mem {

struct ModuleInfo {
    QString name;
    quint64 base = 0;
    quint64 size = 0;
};

struct ProcessSnapshotEntry {
    qint64 pid = 0;
    qint64 parentPid = 0;
    QString exeName;
    QString exePath;
    quint64 workingSet = 0;
    bool attachable = false;
};

struct WriterAnalyzeSnapshot {
    bool ok = false;
    QString error;
    void *readHandle = nullptr; // duplicated PROCESS_VM_READ | PROCESS_QUERY_INFORMATION
    qint64 pid = 0;
    bool is64Bit = true;
    QList<ModuleInfo> modules;
};

inline bool parseAddress(const QJsonValue &val, quint64 *out)
{
    if (!out)
        return false;
    if (val.isDouble()) {
        const double d = val.toDouble();
        if (!std::isfinite(d) || d < 0.0 || std::floor(d) != d)
            return false;
        *out = static_cast<quint64>(d);
        return true;
    }
    if (val.isString()) {
        const QString s = val.toString().trimmed();
        if (s.isEmpty())
            return false;
        bool ok = false;
        if (s.startsWith(QStringLiteral("0x"), Qt::CaseInsensitive)) {
            const quint64 v = s.mid(2).toULongLong(&ok, 16);
            if (!ok)
                return false;
            *out = v;
            return true;
        }
        static const QRegularExpression hexLetter(QStringLiteral("[a-fA-F]"));
        if (s.contains(hexLetter)) {
            const quint64 v = s.toULongLong(&ok, 16);
            if (!ok)
                return false;
            *out = v;
            return true;
        }
        const quint64 v = s.toULongLong(&ok, 10);
        if (!ok)
            return false;
        *out = v;
        return true;
    }
    return false;
}

inline QString formatAddress(quint64 address)
{
    return QStringLiteral("0x%1").arg(QString::number(address, 16).toUpper());
}

} // namespace agt::mem
