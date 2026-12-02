#pragma once

#include <QByteArray>
#include <QString>
#include <QVector>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>

namespace parsers::dxarchive {

enum class DxArchiveStatus : uint8_t {
    Ok = 0,
    IoError,
    InvalidMagic,
    UnsupportedCustomKey,
    CorruptArchive,
    Cancelled
};

struct DxEntryInfo {
    QString relPath;
    uint64_t originalSize = 0;
    uint64_t packedSize = 0;
    bool isDirectory = false;
};

// Clean-room Apache-2.0 read-only DXArchive v8 / v6 / v5 selective extractor.
class DxArchive {
public:
    DxArchive();
    ~DxArchive();
    DxArchive(DxArchive &&other) noexcept;
    DxArchive &operator=(DxArchive &&other) noexcept;
    DxArchive(const DxArchive &) = delete;
    DxArchive &operator=(const DxArchive &) = delete;

    static DxArchiveStatus open(const QString &archivePath,
                                DxArchive &out,
                                QString *errorOut = nullptr);

    const QVector<DxEntryInfo> &entries() const;

    DxArchiveStatus extractMatching(
        const std::function<bool(const QString &relPath)> &predicate,
        const std::function<bool(const QString &relPath, const QByteArray &bytes)> &onFile,
        const std::atomic<bool> &cancelFlag,
        QString *errorOut = nullptr) const;

    DxArchiveStatus extractAll(
        const QString &destDir,
        const std::atomic<bool> &cancelFlag,
        QString *errorOut = nullptr) const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace parsers::dxarchive
