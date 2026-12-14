// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <QString>
#include <QtGlobal>

namespace agt::detect {

struct UnityVersion {
    int major = 0;
    int minor = 0;
    int patch = 0;
    QString raw;

    bool valid() const { return major > 0; }
    QString shortString() const
    {
        return valid() ? QStringLiteral("%1.%2.%3").arg(major).arg(minor).arg(patch) : QString();
    }
};

struct Il2CppMetadataProbe {
    bool validHeader = false;
    bool encrypted = false;
    int version = 0;
    quint32 magic = 0;
    QString warning;
};

// Reads PE COFF Machine type: 0x014C = x86, 0x8664 = x64, 0 = unreadable / non-PE / unsupported arch.
quint16 readPEMachineType(const QString &exePath);

// Detects Unity engine version from UnityPlayer.dll VERSIONINFO or *_Data/{globalgamemanagers,data.unity3d}.
UnityVersion detectUnityVersion(const QString &gameDir);

// Inspects an IL2CPP global-metadata.dat header (magic 0xFAB11BAF and metadata version).
Il2CppMetadataProbe inspectIl2CppMetadata(const QString &metadataPath);

// Detects the IL2CPP global-metadata.dat version under gameDir/*_Data/il2cpp_data/Metadata/ (0 if absent/encrypted).
int detectIl2CppMetadataVersion(const QString &gameDir);

// Returns true when a Mono game's Managed/mscorlib.dll is stripped (missing GetPEKind symbol).
bool isMonoCorlibStripped(const QString &gameDir);

} // namespace agt::detect
