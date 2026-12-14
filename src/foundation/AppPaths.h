// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <QString>

namespace agt::paths {

// Directory containing the running executable (fallback: current directory if QCoreApplication is absent).
QString exeDir();

// Primary configuration file path (<exeDir>/config.ini).
QString configIniPath();

// Session log directory (honors UNITYTOOLS_LOGS_DIR; default <exeDir>/logs).
QString logsDir();

// Runtime state/handshake/IPC directory (<AppLocalDataLocation>/runtime).
QString runtimeDir();

// Backup store root directory (honors UNITYTOOLS_BACKUP_DIR; default <exeDir>/backups).
QString backupsRoot();
inline QString backupsDir() { return backupsRoot(); }

// Built-in local model storage directory (<exeDir>/models).
QString modelsDir();

// Vendor package directory (honors UNITYTOOLS_VENDOR_DIR, probes up to 6 parents, fallback <exeDir>/vendor).
QString vendorDir();

// Locates a relative tool/asset path walking up to 5 parent directories from exeDir().
QString findToolFile(const QString &relPath);

// Locates the primary game executable inside gameDir (*_Data matching exe preferred, otherwise first non-utility .exe).
QString findGameExe(const QString &gameDir);

// Reads a Windows VERSIONINFO string field (e.g. CompanyName, ProductName, ProductVersion) from an executable/DLL.
QString exeVersionString(const QString &exePath, const QString &field);

} // namespace agt::paths
