// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "foundation/IniDocument.h"

#include "foundation/SafeFs.h"

#include <QFile>
#include <QStringDecoder>

#ifdef Q_OS_WIN
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace agt {

namespace {

bool decodeStrictUtf8(const QByteArray &bytes, QString *out)
{
    QStringDecoder dec(QStringDecoder::Utf8);
    const QString decoded = dec.decode(bytes);
    if (dec.hasError())
        return false;
    if (out)
        *out = decoded;
    return true;
}

#ifdef Q_OS_WIN
bool decodeCodePageWin32(UINT cp, DWORD flags, const QByteArray &bytes, QString *out)
{
    if (bytes.isEmpty()) {
        if (out) out->clear();
        return true;
    }
    const int needed = MultiByteToWideChar(cp, flags, bytes.constData(), int(bytes.size()), nullptr, 0);
    if (needed <= 0)
        return false;
    QString res(needed, QChar());
    const int written = MultiByteToWideChar(
        cp, flags, bytes.constData(), int(bytes.size()),
        reinterpret_cast<LPWSTR>(res.data()), needed);
    if (written <= 0)
        return false;
    res.resize(written);
    if (out)
        *out = std::move(res);
    return true;
}

bool encodeCodePageWin32(UINT cp, const QString &text, QByteArray *out)
{
    if (text.isEmpty()) {
        if (out) out->clear();
        return true;
    }
    BOOL usedDefault = FALSE;
    const int needed = WideCharToMultiByte(
        cp, WC_NO_BEST_FIT_CHARS,
        reinterpret_cast<LPCWSTR>(text.utf16()), int(text.size()),
        nullptr, 0, nullptr, &usedDefault);
    if (needed <= 0 || usedDefault)
        return false;
    QByteArray buf(needed, '\0');
    usedDefault = FALSE;
    const int written = WideCharToMultiByte(
        cp, WC_NO_BEST_FIT_CHARS,
        reinterpret_cast<LPCWSTR>(text.utf16()), int(text.size()),
        buf.data(), needed, nullptr, &usedDefault);
    if (written <= 0 || usedDefault)
        return false;
    buf.resize(written);
    if (out)
        *out = std::move(buf);
    return true;
}
#endif

} // namespace

bool IniDocument::load(const QString &path, QString *err)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        if (err) *err = f.errorString();
        return false;
    }
    const QByteArray raw = f.readAll();
    f.close();
    return loadFromBytes(raw);
}

bool IniDocument::loadFromBytes(const QByteArray &rawBytes)
{
    m_lines.clear();
    m_hasBom = false;
    m_wasShiftJis = false;
    m_eol = QStringLiteral("\r\n");
    m_trailingNewline = true;

    QByteArray payload = rawBytes;
    if (payload.startsWith("\xEF\xBB\xBF")) {
        m_hasBom = true;
        payload = payload.mid(3);
    }

    QString text;
    if (m_hasBom) {
        text = QString::fromUtf8(payload);
    } else if (!decodeStrictUtf8(payload, &text)) {
#ifdef Q_OS_WIN
        // Legacy Japanese game INI fallback (CP 932 Shift-JIS, then system ANSI)
        if (decodeCodePageWin32(932, MB_ERR_INVALID_CHARS, payload, &text)) {
            m_wasShiftJis = true;
        } else if (!decodeCodePageWin32(CP_ACP, 0, payload, &text)) {
            text = QString::fromUtf8(payload);
        }
#else
        text = QString::fromUtf8(payload);
#endif
    }

    if (text.isEmpty())
        return true;

    m_eol = text.contains(QStringLiteral("\r\n")) ? QStringLiteral("\r\n") : QStringLiteral("\n");
    m_trailingNewline = text.endsWith(QLatin1Char('\n'));

    m_lines = text.split(QLatin1Char('\n'));
    if (m_trailingNewline && !m_lines.isEmpty() && m_lines.last().isEmpty())
        m_lines.removeLast();
    for (QString &line : m_lines) {
        if (line.endsWith(QLatin1Char('\r')))
            line.chop(1);
    }
    if (!m_lines.isEmpty() && m_lines.first().startsWith(QChar(0xFEFF))) {
        m_hasBom = true;
        m_lines.first().remove(0, 1);
    }
    return true;
}

QByteArray IniDocument::serialize() const
{
    QString joined = m_lines.join(m_eol);
    if (m_trailingNewline && !m_lines.isEmpty())
        joined += m_eol;

    if (m_wasShiftJis && !m_hasBom) {
#ifdef Q_OS_WIN
        QByteArray sjis;
        if (encodeCodePageWin32(932, joined, &sjis))
            return sjis;
#endif
    }

    QByteArray out;
    if (m_hasBom)
        out.append("\xEF\xBB\xBF", 3);
    out.append(joined.toUtf8());
    return out;
}

bool IniDocument::saveAtomic(const QString &path, QString *err) const
{
    return fs::writeAtomic(path, serialize(), err);
}

int IniDocument::findKeyLine(const QString &section, const QString &key,
                             int *secLineOut, int *lastSectionLineOut) const
{
    int sec = -1;
    int lastLine = -1;
    const QString secHeader = QLatin1Char('[') + section + QLatin1Char(']');

    for (int i = 0; i < m_lines.size(); ++i) {
        const QString trimmed = m_lines[i].trimmed();
        if (trimmed.startsWith(QLatin1Char('[')) && trimmed.endsWith(QLatin1Char(']'))) {
            if (sec >= 0)
                break;
            if (trimmed.compare(secHeader, Qt::CaseInsensitive) == 0) {
                sec = i;
                lastLine = i;
            }
            continue;
        }
        if (sec >= 0) {
            if (!trimmed.isEmpty())
                lastLine = i;
            if (!trimmed.startsWith(QLatin1Char('#')) && !trimmed.startsWith(QLatin1Char(';'))) {
                const qsizetype eq = trimmed.indexOf(QLatin1Char('='));
                if (eq > 0 && trimmed.left(eq).trimmed().compare(key, Qt::CaseInsensitive) == 0) {
                    if (secLineOut) *secLineOut = sec;
                    if (lastSectionLineOut) *lastSectionLineOut = lastLine;
                    return i;
                }
            }
        }
    }
    if (secLineOut) *secLineOut = sec;
    if (lastSectionLineOut) *lastSectionLineOut = lastLine;
    return -1;
}

bool IniDocument::hasSection(const QString &section) const
{
    int sec = -1;
    findKeyLine(section, QString(), &sec, nullptr);
    return sec >= 0;
}

bool IniDocument::hasKey(const QString &section, const QString &key) const
{
    return findKeyLine(section, key) >= 0;
}

QString IniDocument::value(const QString &section, const QString &key, const QString &defaultValue) const
{
    const int idx = findKeyLine(section, key);
    if (idx < 0)
        return defaultValue;
    const QString &line = m_lines[idx];
    const qsizetype eq = line.indexOf(QLatin1Char('='));
    if (eq < 0)
        return defaultValue;
    return line.mid(eq + 1).trimmed();
}

void IniDocument::setValue(const QString &section, const QString &key, const QString &val)
{
    int sec = -1;
    int lastLine = -1;
    const int idx = findKeyLine(section, key, &sec, &lastLine);
    if (idx >= 0) {
        const QString &existing = m_lines[idx];
        const qsizetype eq = existing.indexOf(QLatin1Char('='));
        if (eq >= 0) {
            qsizetype afterEq = eq + 1;
            while (afterEq < existing.size()
                   && (existing[afterEq] == QLatin1Char(' ') || existing[afterEq] == QLatin1Char('\t'))) {
                ++afterEq;
            }
            const QString spacingAfterEq = existing.mid(eq + 1, afterEq - (eq + 1));
            m_lines[idx] = existing.left(eq + 1) + spacingAfterEq + val;
            return;
        }
        m_lines[idx] = key + QStringLiteral(" = ") + val;
        return;
    }

    const QString entry = key + QStringLiteral(" = ") + val;
    if (sec >= 0) {
        m_lines.insert(lastLine + 1, entry);
        return;
    }
    if (!m_lines.isEmpty() && !m_lines.last().trimmed().isEmpty())
        m_lines.append(QString());
    m_lines.append(QLatin1Char('[') + section + QLatin1Char(']'));
    m_lines.append(entry);
}

bool IniDocument::removeKey(const QString &section, const QString &key)
{
    const int idx = findKeyLine(section, key);
    if (idx < 0)
        return false;
    m_lines.removeAt(idx);
    return true;
}

} // namespace agt
