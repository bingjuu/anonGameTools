// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "detect/UnityVersionProbe.h"
#include "foundation/AppPaths.h"

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QStringList>

#ifdef Q_OS_WIN
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace agt::detect {

namespace {

constexpr quint32 kIl2CppMetadataMagic = 0xFAB11BAFu;

#ifdef Q_OS_WIN
QByteArray readVersionResource(const QString &exePath)
{
    const QString native = QDir::toNativeSeparators(exePath);
    DWORD handle = 0;
    const DWORD size = GetFileVersionInfoSizeW(reinterpret_cast<const wchar_t *>(native.utf16()), &handle);
    if (!size)
        return QByteArray();
    QByteArray data(int(size), 0);
    if (!GetFileVersionInfoW(reinterpret_cast<const wchar_t *>(native.utf16()), 0, size, data.data()))
        return QByteArray();
    return data;
}
#endif

} // namespace

quint16 readPEMachineType(const QString &exePath)
{
    QFile f(exePath);
    if (!f.open(QIODevice::ReadOnly))
        return 0;
    const QByteArray all = f.readAll();
    if (all.size() < 0x40)
        return 0;
    const quint32 eLfanew = quint32(quint8(all[0x3C]))
                          | (quint32(quint8(all[0x3D])) << 8)
                          | (quint32(quint8(all[0x3E])) << 16)
                          | (quint32(quint8(all[0x3F])) << 24);
    if (quint64(eLfanew) + 6 > quint64(all.size()))
        return 0;
    if (!(all[int(eLfanew)] == 'P' && all[int(eLfanew) + 1] == 'E'
          && all[int(eLfanew) + 2] == 0 && all[int(eLfanew) + 3] == 0)) {
        return 0;
    }
    const quint16 machine = quint16(quint8(all[int(eLfanew) + 4]))
                          | (quint16(quint8(all[int(eLfanew) + 5])) << 8);
    return (machine == 0x014C || machine == 0x8664) ? machine : quint16(0);
}

UnityVersion detectUnityVersion(const QString &gameDir)
{
    if (gameDir.isEmpty())
        return {};
    const QDir d(gameDir);
    const QString unityPlayer = d.absoluteFilePath(QStringLiteral("UnityPlayer.dll"));
    if (QFileInfo::exists(unityPlayer)) {
        const QString prodVer = agt::paths::exeVersionString(unityPlayer, QStringLiteral("ProductVersion"));
        static const QRegularExpression reDll(QStringLiteral("^(\\d+)\\.(\\d+)\\.(\\d+)"));
        const QRegularExpressionMatch m = reDll.match(prodVer);
        if (m.hasMatch()) {
            const UnityVersion v{m.captured(1).toInt(), m.captured(2).toInt(), m.captured(3).toInt(), prodVer};
            if (v.valid())
                return v;
        }
#ifdef Q_OS_WIN
        QByteArray verData = readVersionResource(unityPlayer);
        VS_FIXEDFILEINFO *ffi = nullptr;
        UINT ffiLen = 0;
        if (!verData.isEmpty()
            && VerQueryValueW(verData.data(), L"\\", reinterpret_cast<LPVOID *>(&ffi), &ffiLen)
            && ffi && ffiLen >= sizeof(VS_FIXEDFILEINFO)) {
            const int maj = int(HIWORD(ffi->dwProductVersionMS));
            const int min = int(LOWORD(ffi->dwProductVersionMS));
            const int pat = int(HIWORD(ffi->dwProductVersionLS));
            if (maj > 0) {
                return {maj, min, pat,
                        QStringLiteral("%1.%2.%3.%4").arg(maj).arg(min).arg(pat).arg(LOWORD(ffi->dwProductVersionLS))};
            }
        }
#endif
    }

    static const QRegularExpression reData(QStringLiteral("\\b(\\d{4})\\.(\\d+)\\.(\\d+)[abfp]\\d+\\b"));
    for (const QFileInfo &di : d.entryInfoList(QStringList() << QStringLiteral("*_Data"), QDir::Dirs)) {
        for (const char *rel : {"globalgamemanagers", "data.unity3d"}) {
            QFile f(di.absoluteFilePath() + QLatin1Char('/') + QLatin1String(rel));
            if (!f.open(QIODevice::ReadOnly))
                continue;
            const QString head = QString::fromLatin1(f.read(4096));
            const QRegularExpressionMatch m = reData.match(head);
            if (m.hasMatch())
                return {m.captured(1).toInt(), m.captured(2).toInt(), m.captured(3).toInt(), m.captured(0)};
        }
    }
    return {};
}

Il2CppMetadataProbe inspectIl2CppMetadata(const QString &metadataPath)
{
    Il2CppMetadataProbe probe;
    QFile f(metadataPath);
    if (!f.open(QIODevice::ReadOnly))
        return probe;
    const QByteArray head = f.read(8);
    if (head.size() < 8)
        return probe;
    auto u32 = [&head](int off) -> quint32 {
        return quint32(quint8(head[off]))
             | (quint32(quint8(head[off + 1])) << 8)
             | (quint32(quint8(head[off + 2])) << 16)
             | (quint32(quint8(head[off + 3])) << 24);
    };
    const quint32 magic = u32(0);
    const quint32 ver = u32(4);
    probe.validHeader = true;
    probe.magic = magic;
    if (magic == kIl2CppMetadataMagic) {
        probe.encrypted = false;
        probe.version = (ver <= 0x7FFFFFFFu) ? int(ver) : 0;
    } else {
        probe.encrypted = true;
        probe.version = 0;
        const QString hexMagic = QStringLiteral("0x%1").arg(
            QString::number(magic, 16).toUpper().rightJustified(8, QLatin1Char('0')));
        probe.warning = QStringLiteral(
            "Encrypted/custom IL2CPP global-metadata.dat magic (%1); BepInEx IL2CPP interop may fail").arg(hexMagic);
    }
    return probe;
}

int detectIl2CppMetadataVersion(const QString &gameDir)
{
    if (gameDir.isEmpty())
        return 0;
    const QDir d(gameDir);
    for (const QFileInfo &di : d.entryInfoList(QStringList{QStringLiteral("*_Data")}, QDir::Dirs | QDir::NoDotAndDotDot)) {
        const QString meta = di.absoluteFilePath() + QStringLiteral("/il2cpp_data/Metadata/global-metadata.dat");
        if (QFileInfo::exists(meta))
            return inspectIl2CppMetadata(meta).version;
    }
    return 0;
}

bool isMonoCorlibStripped(const QString &gameDir)
{
    if (gameDir.isEmpty())
        return false;
    const QByteArray needle("\0GetPEKind\0", 11);
    const QDir d(gameDir);
    for (const QFileInfo &di : d.entryInfoList(QStringList() << QStringLiteral("*_Data"), QDir::Dirs)) {
        QFile f(di.absoluteFilePath() + QStringLiteral("/Managed/mscorlib.dll"));
        if (!f.exists())
            continue;
        if (!f.open(QIODevice::ReadOnly))
            return false;
        QByteArray buf;
        char chunk[65536];
        qint64 n = 0;
        while ((n = f.read(chunk, sizeof(chunk))) > 0) {
            buf.append(chunk, int(n));
            if (buf.contains(needle))
                return false;
            if (buf.size() > needle.size() - 1)
                buf.remove(0, buf.size() - (needle.size() - 1));
        }
        return true;
    }
    return false;
}

} // namespace agt::detect
