// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "OfflineCodecHelpers.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QRegularExpression>
#include <QSaveFile>

namespace workshop {
namespace detail {

bool hasTranslatableContent(const QString &text)
{
    if (text.isEmpty()) return false;
    for (const QChar ch : text) {
        if (ch.isLetter()) return true;
    }
    return false;
}

void EntryCollector::add(const QString &sourceText,
                         const QString &contextKey,
                         const QString &category,
                         const QString &fileRelPath)
{
    if (!hasTranslatableContent(sourceText)) return;
    m_out.entries.push_back(ExtractedTextEntry{sourceText, contextKey, category, fileRelPath});
    const std::string key = sourceText.toStdString();
    if (m_seen.insert(key).second) {
        m_out.uniqueTexts.append(sourceText);
    }
}

bool readAllBytes(const QString &path, QByteArray &out, QString *errOut)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        if (errOut) *errOut = QStringLiteral("Failed to open %1: %2").arg(path, f.errorString());
        return false;
    }
    out = f.readAll();
    return true;
}

bool writeAtomicBytes(const QString &path, const QByteArray &bytes, QString *errOut)
{
    const QFileInfo fi(path);
    if (!QDir().mkpath(fi.absolutePath())) {
        if (errOut) *errOut = QStringLiteral("Failed to create directory: %1").arg(fi.absolutePath());
        return false;
    }
    QSaveFile sf(path);
    if (!sf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (errOut) *errOut = QStringLiteral("Failed to open %1 for write: %2").arg(path, sf.errorString());
        return false;
    }
    if (!bytes.isEmpty() && sf.write(bytes) != bytes.size()) {
        sf.cancelWriting();
        if (errOut) *errOut = QStringLiteral("Short write to %1: %2").arg(path, sf.errorString());
        return false;
    }
    if (!sf.commit()) {
        if (errOut) *errOut = QStringLiteral("Failed to commit %1: %2").arg(path, sf.errorString());
        return false;
    }
    return true;
}

QByteArray stripUtf8Bom(const QByteArray &raw, bool *hadBom)
{
    if (raw.size() >= 3 && uint8_t(raw[0]) == 0xEF && uint8_t(raw[1]) == 0xBB && uint8_t(raw[2]) == 0xBF) {
        if (hadBom) *hadBom = true;
        return raw.mid(3);
    }
    if (hadBom) *hadBom = false;
    return raw;
}

QString toQString(const std::string &s)
{
    return QString::fromUtf8(s.data(), int(s.size()));
}

std::string toStdUtf8(const QString &s)
{
    const QByteArray ba = s.toUtf8();
    return std::string(ba.constData(), size_t(ba.size()));
}

QStringList splitTranslatedBlock(const QString &translated, int targetLines)
{
    QStringList parts = translated.split(QLatin1Char('\n'));
    if (targetLines <= 1) {
        return {translated};
    }
    if (parts.size() == targetLines) {
        return parts;
    }
    if (parts.size() < targetLines) {
        while (parts.size() < targetLines) parts.append(QString());
        return parts;
    }
    // More lines than original slots: keep first targetLines-1 lines and join the rest on the last slot
    QStringList out;
    out.reserve(targetLines);
    for (int i = 0; i < targetLines - 1; ++i) out.append(parts[i]);
    QString tail;
    for (int i = targetLines - 1; i < parts.size(); ++i) {
        if (i > targetLines - 1) tail += QLatin1Char('\n');
        tail += parts[i];
    }
    out.append(tail);
    return out;
}


// =========================================================================
// Shared text helpers for long-tail codecs
// =========================================================================

bool looksLikeAssetOrCodeToken(const QString &s)
{
    const QString t = s.trimmed();
    if (t.isEmpty()) return true;
    if (t.startsWith(QStringLiteral("res://"), Qt::CaseInsensitive)
        || t.startsWith(QStringLiteral("uid://"), Qt::CaseInsensitive)
        || t.startsWith(QStringLiteral("user://"), Qt::CaseInsensitive)
        || t.startsWith(QStringLiteral("http://"), Qt::CaseInsensitive)
        || t.startsWith(QStringLiteral("https://"), Qt::CaseInsensitive)) {
        return true;
    }
    bool hasSpace = false;
    bool hasNonAscii = false;
    for (const QChar c : t) {
        if (c.isSpace()) hasSpace = true;
        if (c.unicode() >= 0x80u) hasNonAscii = true;
    }
    static constexpr const char *kExts[] = {
        ".png", ".jpg", ".jpeg", ".webp", ".bmp", ".gif", ".ogg", ".wav", ".mp3",
        ".tscn", ".tres", ".gd", ".gdc", ".shader", ".gdshader", ".lua", ".json",
        ".xml", ".csv", ".po", ".ttf", ".otf", ".fnt", ".dll", ".exe", ".pck", ".pfs"
    };
    const QString low = t.toLower();
    if (!hasSpace) {
        for (const char *ext : kExts) {
            if (low.endsWith(QLatin1String(ext))) return true;
        }
    }
    if (!hasNonAscii && !hasSpace) {
        if (t.contains(QLatin1Char('/')) || t.contains(QLatin1Char('\\')) || t.contains(QLatin1Char('_'))) {
            return true;
        }
    }
    return false;
}

QString unescapeCQuoted(const QString &inner)
{
    QString out;
    out.reserve(inner.size());
    for (int i = 0; i < inner.size(); ++i) {
        if (inner[i] == QLatin1Char('\\') && i + 1 < inner.size()) {
            const QChar nxt = inner[++i];
            switch (nxt.unicode()) {
            case 'n': out += QLatin1Char('\n'); break;
            case 'r': out += QLatin1Char('\r'); break;
            case 't': out += QLatin1Char('\t'); break;
            case '\\': out += QLatin1Char('\\'); break;
            case '"': out += QLatin1Char('"'); break;
            case '\'': out += QLatin1Char('\''); break;
            default:
                out += QLatin1Char('\\');
                out += nxt;
                break;
            }
        } else {
            out += inner[i];
        }
    }
    return out;
}

QString escapeCQuoted(const QString &val, QChar quoteChar)
{
    QString out;
    out.reserve(val.size() + 8);
    for (const QChar c : val) {
        if (c == QLatin1Char('\\')) out += QStringLiteral("\\\\");
        else if (c == quoteChar) { out += QLatin1Char('\\'); out += quoteChar; }
        else if (c == QLatin1Char('\n')) out += QStringLiteral("\\n");
        else if (c == QLatin1Char('\r')) out += QStringLiteral("\\r");
        else if (c == QLatin1Char('\t')) out += QStringLiteral("\\t");
        else out += c;
    }
    return out;
}


} // namespace detail

// =========================================================================
// ControlTokenGuard
// =========================================================================

QStringList ControlTokenGuard::extractTokens(const QString &text)
{
    if (text.isEmpty()) return {};
    static const QRegularExpression kTokenRe(QString::fromLatin1(
        // 1. Twine SugarCube macros <<...>>
        R"RE(<<[^>]+>>)RE"
        // 2. Twine links: preserve target part (|target]], ->target]], [[target<-)
        R"RE(|\[\[[^\[\]|<>]+<-|(?:->|\|)[^\[\]]+\]\])RE"
        // 3. Tyrano / Artemis inline tags [r][l][p][cm][er][ruby ...] & Java scripting tokens [pc.name]
        R"RE(|\[(?:r|l|p|cm|er|ruby(?:\s+[^\]]*)?)\]|\[[A-Za-z_][A-Za-z0-9_]*\.[A-Za-z0-9_.()]+\])RE"
        // 4. Bracketed backslash control codes: \V[n], \C[n], \N[n], \P[n], \I[n], \cself[n], \s[n], \v[n], \f[n], \PX[n], \FS[n], etc.
        R"RE(|\\[A-Za-z]+\[[^\]]*\])RE"
        // 5. Single-char backslash control codes: \G, \E, \., \|, \!, \{, \}, \>, \<, \^, \$, \\, \@, \-
        R"RE(|\\(?:G|E|\.|\\|\||!|\{|\}|>|<|\^|\$|@|-))RE"
        // 6. Printf / Qt placeholders & {{X}}
        R"RE(|\{\{[A-Za-z0-9_]+\}\}|%(?:\d+|[diuoxXfFeEgGaAcspn%]))RE"
        // 7. Twine variables ($var)
        R"RE(|(?<![A-Za-z0-9_])\$[A-Za-z_][A-Za-z0-9_.]*)RE"
    ), QRegularExpression::CaseInsensitiveOption);

    QStringList tokens;
    auto it = kTokenRe.globalMatch(text);
    while (it.hasNext()) {
        tokens.append(it.next().captured(0));
    }
    return tokens;
}

bool ControlTokenGuard::tokensPreserved(const QString &source, const QString &translated)
{
    const QStringList srcTokens = extractTokens(source);
    if (srcTokens.isEmpty()) return true;
    const QStringList dstTokens = extractTokens(translated);

    QHash<QString, int> dstCounts;
    for (const QString &t : dstTokens) {
        dstCounts[t] = dstCounts.value(t, 0) + 1;
    }
    QHash<QString, int> srcCounts;
    for (const QString &t : srcTokens) {
        srcCounts[t] = srcCounts.value(t, 0) + 1;
    }
    for (auto it = srcCounts.cbegin(); it != srcCounts.cend(); ++it) {
        if (dstCounts.value(it.key(), 0) < it.value()) {
            return false;
        }
    }
    return true;
}


} // namespace workshop
