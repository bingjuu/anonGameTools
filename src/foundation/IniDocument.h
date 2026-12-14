// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <QByteArray>
#include <QString>
#include <QStringList>

namespace agt {

// Line-preserving INI editor preserving UTF-8 BOM, comments (# / ;), blank lines,
// CRLF/LF endings, spacing around '=', and Shift-JIS fallback decoding for legacy JP game configs.
class IniDocument {
public:
    bool load(const QString &path, QString *err = nullptr);
    bool loadFromBytes(const QByteArray &rawBytes);

    QByteArray serialize() const;
    bool saveAtomic(const QString &path, QString *err = nullptr) const;

    bool hasSection(const QString &section) const;
    bool hasKey(const QString &section, const QString &key) const;
    QString value(const QString &section, const QString &key, const QString &defaultValue = {}) const;
    void setValue(const QString &section, const QString &key, const QString &val);
    bool removeKey(const QString &section, const QString &key);

    bool hasUtf8Bom() const noexcept { return m_hasBom; }
    void setHasUtf8Bom(bool bom) noexcept { m_hasBom = bom; }
    QString lineEnding() const { return m_eol; }
    void setLineEnding(const QString &eol) { m_eol = eol.isEmpty() ? QStringLiteral("\r\n") : eol; }

private:
    int findKeyLine(const QString &section, const QString &key,
                    int *secLineOut = nullptr, int *lastSectionLineOut = nullptr) const;

    QStringList m_lines;
    QString m_eol = QStringLiteral("\r\n");
    bool m_hasBom = false;
    bool m_wasShiftJis = false;
    bool m_trailingNewline = true;
};

} // namespace agt
