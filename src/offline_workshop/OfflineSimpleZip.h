#pragma once
// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include <QByteArray>
#include <QFile>
#include <QHash>
#include <QString>
#include <QVector>
#include <cstdint>

namespace workshop::detail {

uint32_t zipCrc32(const uint8_t *data, size_t len);
bool inflateRawDeflate(const uint8_t *src, size_t srcLen, QByteArray &out, size_t maxOut = 64u * 1024u * 1024u);

class SimpleZipArchive {
public:
    struct Entry {
        QString name;
        QByteArray rawName;
        uint16_t method = 0;
        uint16_t flags = 0;
        uint32_t crc32 = 0;
        uint32_t compressedSize = 0;
        uint32_t uncompressedSize = 0;
        uint64_t localHeaderOffset = 0; // Absolute file offset (including zipBaseOffset)
    };

    bool open(const QString &path);
    const QVector<Entry> &entries() const { return m_entries; }
    uint64_t zipBaseOffset() const { return m_zipBaseOffset; }
    bool locateEntryData(QFile &f, const Entry &e, uint64_t &outDataPos) const;
    bool readRawCompressed(const Entry &e, QByteArray &outComp) const;
    bool readEntry(const Entry &e, QByteArray &outBytes) const;
    bool rebuildWithReplacements(const QString &destPath, const QHash<QString, QByteArray> &replacements, QString *errOut = nullptr) const;

private:
    QString m_path;
    uint64_t m_zipBaseOffset = 0;
    QVector<Entry> m_entries;
};

} // namespace workshop::detail
