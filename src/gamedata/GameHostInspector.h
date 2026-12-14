#pragma once
#include <QJsonArray>
#include <QJsonObject>
#include <QString>

namespace hostinspect {

struct UnityAppInfo {
    QString company;
    QString product;
    QString appInfoPath;
    bool valid() const { return !company.isEmpty() && !product.isEmpty(); }
};

// Reads first two non-empty lines (company, product) from <gameDir>/*_Data/app.info,
// falling back to the game executable VERSIONINFO (CompanyName / ProductName) when app.info is absent.
UnityAppInfo readUnityAppInfo(const QString &gameDir);

// Reads Unity Windows PlayerPrefs from HKCU\<regRootOverride or "Software">\<company>\<product>
// via Win32 RegOpenKeyExW / RegEnumValueW.
// Strips Unity's _h<digits> hash suffix and decodes REG_DWORD (4-byte int32 / 8-byte Unity double),
// REG_QWORD (int64), REG_SZ / REG_EXPAND_SZ, and null-terminated UTF-8 REG_BINARY.
QJsonObject readPlayerPrefs(const QString &company,
                            const QString &product,
                            const QString &query = QString(),
                            int limit = 100,
                            const QString &regRootOverride = QString());

// Scans %USERPROFILE%/AppData/LocalLow/<company>/<product>, <gameDir>/*_Data/StreamingAssets,
// <gameDir>/StreamingAssets, and common game-local save folders for small plain-text save/config/script files.
// Strictly skips UnityFS/UnityWeb/UnityRaw headers, binary magic headers, and files containing NUL bytes.
QJsonObject listReadableSaveFiles(const QString &gameDir,
                                  const QString &company,
                                  const QString &product,
                                  const QString &query = QString(),
                                  int limit = 20);

// Scans <gameDir>/*_Data/il2cpp_data/Metadata/global-metadata.dat for IL2CPP string literals
// matching query (case-insensitive), supporting both v24-v34 (8-byte {length, dataIndex} entries)
// and v35+ / v39 / v108 (4-byte uint32 offset entries with triple or pair header).
// Each match includes +-3 neighboring string literals for local context.
// Strictly bounds-checks all header offsets/sizes and safely returns an empty result on missing or malformed files.
QJsonObject searchIl2CppMetadataStrings(const QString &gameDir,
                                        const QString &query,
                                        int limit = 25,
                                        int offset = 0);

} // namespace hostinspect
