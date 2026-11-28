#pragma once
#include <QByteArray>
#include <QString>
#include <QtGlobal>

struct CapturedFrame {
    bool ok = false;
    QString error;
    QString hint;
    QString windowTitle;
    QString method;
    int width = 0;
    int height = 0;
    int origWidth = 0;
    int origHeight = 0;
    QByteArray jpegBytes;
};

CapturedFrame captureGameWindowByPid(qint64 pid, int maxWidth = 1024, int jpegQuality = 75);
