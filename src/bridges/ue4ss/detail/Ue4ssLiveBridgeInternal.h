#pragma once
// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0
// Internal helpers shared between Ue4ssLiveBridge.cpp and Ue4ssLiveBridge_IpcPump.cpp.

#include "Ue4ssLiveBridge.h"

namespace ue4ss_detail {

inline constexpr const char *kModFolderName      = "AnonGameToolsTranslate";
inline constexpr const char *kIpcDirPrefix       = "ue4ss-ipc-";
inline constexpr int         kIpcPollIntervalMs  = 40;

QString normalizeDirKey(const QString &path);
bool    removeFileIfExists(const QString &path);
bool    writeBytesAtomic(const QString &path, const QByteArray &bytes, QString *errorOut = nullptr);
void    stopIpcPumpForDir(const QString &ipcDir);
void    startIpcPumpForSession(const Ue4ssMountSession &session);

} // namespace ue4ss_detail
