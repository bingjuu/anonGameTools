// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "detail/OfflineCodecHelpers.h"
#include "foundation/BackupStore.h"
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include "foundation/SafeFs.h"
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QStorageInfo>
#include <algorithm>

namespace workshop::detail {
namespace {
// Codec 3: TwineHtmlCodec (Twine SugarCube streaming <tw-passagedata>)
// =========================================================================

QString decodeHtmlEntities(const QString &s)
{
    if (!s.contains(QLatin1Char('&'))) return s;
    QString out;
    out.reserve(s.size());
    const int n = s.size();
    for (int i = 0; i < n; ) {
        if (s[i] == QLatin1Char('&')) {
            const int semi = s.indexOf(QLatin1Char(';'), i + 1);
            if (semi > i && semi - i <= 10) {
                const QStringView ent = QStringView(s).mid(i + 1, semi - i - 1);
                if (ent == u"lt") { out += QLatin1Char('<'); i = semi + 1; continue; }
                if (ent == u"gt") { out += QLatin1Char('>'); i = semi + 1; continue; }
                if (ent == u"amp") { out += QLatin1Char('&'); i = semi + 1; continue; }
                if (ent == u"quot") { out += QLatin1Char('"'); i = semi + 1; continue; }
                if (ent == u"apos" || ent == u"#39" || ent == u"#x27") { out += QLatin1Char('\''); i = semi + 1; continue; }
                if (ent.startsWith(u"#x") || ent.startsWith(u"#X")) {
                    bool ok = false;
                    const uint cp = ent.mid(2).toUInt(&ok, 16);
                    if (ok && cp > 0 && cp <= 0x10FFFF) {
                        out += QString::fromUcs4(&cp, 1);
                        i = semi + 1;
                        continue;
                    }
                } else if (ent.startsWith(u'#')) {
                    bool ok = false;
                    const uint cp = ent.mid(1).toUInt(&ok, 10);
                    if (ok && cp > 0 && cp <= 0x10FFFF) {
                        out += QString::fromUcs4(&cp, 1);
                        i = semi + 1;
                        continue;
                    }
                }
            }
        }
        out += s[i++];
    }
    return out;
}

QString encodeHtmlEntities(const QString &s)
{
    QString out;
    out.reserve(s.size() + s.size() / 8);
    const int n = s.size();
    for (int i = 0; i < n; ++i) {
        const QChar c = s[i];
        switch (c.unicode()) {
        case '&': {
            // Preserve already-valid HTML named entities (e.g. &nbsp;, &mdash;, &hellip;) without double-escaping
            int semi = -1;
            const int limit = std::min(n, i + 34);
            if (i + 2 < limit && s[i + 1].isLetter() && s[i + 1].unicode() < 128) {
                for (int k = i + 2; k < limit; ++k) {
                    const QChar kc = s[k];
                    if (kc == QLatin1Char(';')) {
                        if (k - i >= 3) semi = k;
                        break;
                    }
                    if (!(kc.isLetterOrNumber() && kc.unicode() < 128)) break;
                }
            }
            if (semi > i) {
                out += QStringView(s).mid(i, semi - i + 1);
                i = semi;
            } else {
                out += QStringLiteral("&amp;");
            }
            break;
        }
        case '<': out += QStringLiteral("&lt;"); break;
        case '>': out += QStringLiteral("&gt;"); break;
        case '"': out += QStringLiteral("&quot;"); break;
        default: out += c; break;
        }
    }
    return out;
}

QString extractHtmlAttr(const QByteArray &tagBytes, const char *attrName)
{
    const QString tag = QString::fromUtf8(tagBytes);
    const QString needle = QLatin1String(attrName) + QLatin1Char('=');
    int pos = tag.indexOf(needle, 0, Qt::CaseInsensitive);
    while (pos >= 0) {
        if (pos == 0 || tag[pos - 1].isSpace()) {
            const int valStart = pos + needle.size();
            if (valStart < tag.size() && (tag[valStart] == QLatin1Char('"') || tag[valStart] == QLatin1Char('\''))) {
                const QChar q = tag[valStart];
                const int end = tag.indexOf(q, valStart + 1);
                if (end > valStart) {
                    return decodeHtmlEntities(tag.mid(valStart + 1, end - valStart - 1));
                }
            }
        }
        pos = tag.indexOf(needle, pos + 1, Qt::CaseInsensitive);
    }
    return {};
}

bool isSkippedSugarCubePassageTags(const QString &tags)
{
    if (tags.isEmpty()) return false;
    const QStringList parts = tags.split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
    for (const QString &p : parts) {
        if (p.compare(QStringLiteral("script"), Qt::CaseInsensitive) == 0
            || p.compare(QStringLiteral("stylesheet"), Qt::CaseInsensitive) == 0
            || p.compare(QStringLiteral("widget"), Qt::CaseInsensitive) == 0) {
            return true;
        }
    }
    return false;
}

// Processes a decoded SugarCube passage body. Returns true if modified during apply().
bool processSugarCubePassage(const QString &passageName,
                             const QString &relPath,
                             const QString &decoded,
                             EntryCollector *collector,
                             const MToolDictionary *dict,
                             QString &outModified,
                             int &replaced,
                             int &skipped)
{
    const int n = decoded.size();
    bool anyModified = false;
    if (dict) {
        outModified.clear();
        outModified.reserve(n + n / 8);
    }

    int segIndex = 0;
    int textStart = -1;

    auto flushPlainText = [&](int endPos) {
        if (textStart < 0 || endPos <= textStart) {
            textStart = -1;
            return;
        }
        const QString rawRun = decoded.mid(textStart, endPos - textStart);
        textStart = -1;

        int lead = 0;
        while (lead < rawRun.size() && rawRun[lead].isSpace()) ++lead;
        int trail = rawRun.size();
        while (trail > lead && rawRun[trail - 1].isSpace()) --trail;
        const QString core = rawRun.mid(lead, trail - lead);

        if (!hasTranslatableContent(core)) {
            if (dict) outModified += rawRun;
            return;
        }
        const QString ctx = QStringLiteral("%1#t%2").arg(passageName).arg(segIndex++);
        if (collector) collector->add(core, ctx, QStringLiteral("dialogue"), relPath);
        if (dict) {
            QString tr;
            if (dict->lookup(core, tr) && !tr.isEmpty() && tr != core) {
                outModified += rawRun.left(lead);
                outModified += tr;
                outModified += rawRun.mid(trail);
                anyModified = true;
                ++replaced;
            } else {
                outModified += rawRun;
                ++skipped;
            }
        }
    };

    auto appendSkipped = [&](int startPos, int endPos) {
        if (dict) outModified += decoded.mid(startPos, endPos - startPos);
    };

    auto isIdentStart = [](QChar c) { return c.isLetter() || c == QLatin1Char('_'); };
    auto isIdentCont = [](QChar c) { return c.isLetterOrNumber() || c == QLatin1Char('_'); };

    for (int i = 0; i < n; ) {
        // 1. Block comments /* ... */ or /% ... %/
        if (i + 1 < n && decoded[i] == QLatin1Char('/') && (decoded[i + 1] == QLatin1Char('*') || decoded[i + 1] == QLatin1Char('%'))) {
            flushPlainText(i);
            const QString closer = (decoded[i + 1] == QLatin1Char('*')) ? QStringLiteral("*/") : QStringLiteral("%/");
            const int end = decoded.indexOf(closer, i + 2);
            const int nextPos = (end < 0) ? n : (end + 2);
            appendSkipped(i, nextPos);
            i = nextPos;
            continue;
        }

        // 2. HTML comments <!-- ... -->
        if (i + 3 < n && decoded[i] == QLatin1Char('<') && decoded[i + 1] == QLatin1Char('!')
            && decoded[i + 2] == QLatin1Char('-') && decoded[i + 3] == QLatin1Char('-')) {
            flushPlainText(i);
            const int end = decoded.indexOf(QStringLiteral("-->"), i + 4);
            const int nextPos = (end < 0) ? n : (end + 3);
            appendSkipped(i, nextPos);
            i = nextPos;
            continue;
        }

        // 3. SugarCube macro << ... >>
        if (i + 1 < n && decoded[i] == QLatin1Char('<') && decoded[i + 1] == QLatin1Char('<')) {
            flushPlainText(i);
            int p = i + 2;
            QChar inQuote;
            while (p + 1 < n) {
                if (!inQuote.isNull()) {
                    if (decoded[p] == QLatin1Char('\\') && p + 1 < n) { p += 2; continue; }
                    if (decoded[p] == inQuote) inQuote = QChar();
                    ++p;
                } else {
                    if (decoded[p] == QLatin1Char('"') || decoded[p] == QLatin1Char('\'')) {
                        inQuote = decoded[p++];
                    } else if (decoded[p] == QLatin1Char('>') && decoded[p + 1] == QLatin1Char('>')) {
                        p += 2;
                        break;
                    } else {
                        ++p;
                    }
                }
            }
            if (p + 1 >= n && !(p >= 2 && decoded[p - 2] == QLatin1Char('>') && decoded[p - 1] == QLatin1Char('>'))) {
                p = n;
            }
            const QString macroTag = decoded.mid(i, p - i);
            const QString lowerTag = macroTag.toLower();
            // Skip entire body of <<script>>, <<style>>, <<silently>>
            const char *blockEnd = nullptr;
            if (lowerTag.startsWith(QStringLiteral("<<script"))) blockEnd = "<</script>>";
            else if (lowerTag.startsWith(QStringLiteral("<<style"))) blockEnd = "<</style>>";
            else if (lowerTag.startsWith(QStringLiteral("<<silently"))) blockEnd = "<</silently>>";

            if (blockEnd) {
                const int closePos = decoded.indexOf(QLatin1String(blockEnd), p, Qt::CaseInsensitive);
                const int nextPos = (closePos < 0) ? n : (closePos + int(std::strlen(blockEnd)));
                appendSkipped(i, nextPos);
                i = nextPos;
            } else {
                appendSkipped(i, p);
                i = p;
            }
            continue;
        }

        // 4. HTML tags <tag ...> / </tag>
        if (decoded[i] == QLatin1Char('<') && i + 1 < n
            && (decoded[i + 1].isLetter() || decoded[i + 1] == QLatin1Char('/') || decoded[i + 1] == QLatin1Char('!'))) {
            flushPlainText(i);
            int p = i + 1;
            QChar inQuote;
            while (p < n) {
                if (!inQuote.isNull()) {
                    if (decoded[p] == inQuote) inQuote = QChar();
                } else {
                    if (decoded[p] == QLatin1Char('"') || decoded[p] == QLatin1Char('\'')) inQuote = decoded[p];
                    else if (decoded[p] == QLatin1Char('>')) { ++p; break; }
                }
                ++p;
            }
            appendSkipped(i, p);
            i = p;
            continue;
        }

        // 5. SugarCube links [[ ... ]] (with optional [setter])
        if (i + 1 < n && decoded[i] == QLatin1Char('[') && decoded[i + 1] == QLatin1Char('[')) {
            const int close = decoded.indexOf(QStringLiteral("]]"), i + 2);
            if (close > i + 2) {
                flushPlainText(i);
                const QString inner = decoded.mid(i + 2, close - (i + 2));
                // Handle optional trailing setter [[text|target][setter]]
                QString linkPart = inner;
                QString setterSuffix;
                const int setterPos = inner.indexOf(QStringLiteral("]["));
                if (setterPos >= 0) {
                    linkPart = inner.left(setterPos);
                    setterSuffix = inner.mid(setterPos); // includes "]["
                }

                // Split display vs target
                enum class LinkKind { Pipe, RightArrow, LeftArrow, Bare };
                LinkKind kind = LinkKind::Bare;
                QString displayText = linkPart;
                QString targetName;

                const int pipeIdx = linkPart.indexOf(QLatin1Char('|'));
                const int rightIdx = linkPart.indexOf(QStringLiteral("->"));
                const int leftIdx = linkPart.indexOf(QStringLiteral("<-"));
                if (pipeIdx >= 0) {
                    kind = LinkKind::Pipe;
                    displayText = linkPart.left(pipeIdx);
                    targetName = linkPart.mid(pipeIdx + 1);
                } else if (rightIdx >= 0) {
                    kind = LinkKind::RightArrow;
                    displayText = linkPart.left(rightIdx);
                    targetName = linkPart.mid(rightIdx + 2);
                } else if (leftIdx >= 0) {
                    kind = LinkKind::LeftArrow;
                    targetName = linkPart.left(leftIdx);
                    displayText = linkPart.mid(leftIdx + 2);
                } else {
                    kind = LinkKind::Bare;
                    displayText = linkPart;
                    targetName = linkPart;
                }

                const QString trimmedDisplay = displayText.trimmed();
                if (hasTranslatableContent(trimmedDisplay) && !trimmedDisplay.startsWith(QLatin1Char('$'))
                    && !trimmedDisplay.startsWith(QLatin1Char('_'))) {
                    const QString ctx = QStringLiteral("%1#lnk%2").arg(passageName).arg(segIndex++);
                    if (collector) collector->add(trimmedDisplay, ctx, QStringLiteral("choice"), relPath);
                    if (dict) {
                        QString tr;
                        if (dict->lookup(trimmedDisplay, tr) && !tr.isEmpty() && tr != trimmedDisplay) {
                            QString rebuilt;
                            switch (kind) {
                            case LinkKind::Pipe:
                                rebuilt = QStringLiteral("[[%1|%2%3]]").arg(tr, targetName, setterSuffix);
                                break;
                            case LinkKind::RightArrow:
                                rebuilt = QStringLiteral("[[%1->%2%3]]").arg(tr, targetName, setterSuffix);
                                break;
                            case LinkKind::LeftArrow:
                                rebuilt = QStringLiteral("[[%1<-%2%3]]").arg(targetName, tr, setterSuffix);
                                break;
                            case LinkKind::Bare:
                                // Normalize bare link [[Bare]] -> [[Trans|Bare]] so target NEVER breaks!
                                rebuilt = QStringLiteral("[[%1|%2%3]]").arg(tr, targetName, setterSuffix);
                                break;
                            }
                            outModified += rebuilt;
                            anyModified = true;
                            ++replaced;
                        } else {
                            appendSkipped(i, close + 2);
                            ++skipped;
                        }
                    }
                } else {
                    appendSkipped(i, close + 2);
                }
                i = close + 2;
                continue;
            }
        }

        // 6. SugarCube variable interpolation $foo.bar / _foo.bar
        if ((decoded[i] == QLatin1Char('$') || decoded[i] == QLatin1Char('_'))
            && i + 1 < n && isIdentStart(decoded[i + 1])
            && (i == 0 || !isIdentCont(decoded[i - 1]))) {
            flushPlainText(i);
            int p = i + 2;
            while (p < n && (isIdentCont(decoded[p]) || decoded[p] == QLatin1Char('.'))) ++p;
            appendSkipped(i, p);
            i = p;
            continue;
        }

        // 7. Split text runs on newlines so each line is a clean translation unit
        if (decoded[i] == QLatin1Char('\n') || decoded[i] == QLatin1Char('\r')) {
            flushPlainText(i);
            appendSkipped(i, i + 1);
            ++i;
            continue;
        }

        if (textStart < 0) textStart = i;
        ++i;
    }
    flushPlainText(n);
    return anyModified;
}

class TwineHtmlCodec final : public IOfflineTextCodec {
public:
    QString codecId() const override { return QStringLiteral("twine-html"); }
    QString displayName(int lang) const override
    {
        return lang == 1 ? QStringLiteral("Twine SugarCube HTML") : QStringLiteral("Twine SugarCube HTML");
    }
    bool canHandle(const engine::EngineProfile &profile) const override
    {
        return matchesOfflineCodec(profile, codecId()) && profile.isSugarCube
               && QFileInfo::exists(profile.targetPath);
    }

    bool extract(const engine::EngineProfile &profile,
                 ExtractionResult &out,
                 const std::atomic<bool> &cancelFlag,
                 QString *errorOut) const override
    {
        QElapsedTimer timer;
        timer.start();
        out = ExtractionResult{};
        out.codecId = codecId();
        out.supportsDirectApply = true;

        QFile f(profile.targetPath);
        if (!f.open(QIODevice::ReadOnly)) {
            if (errorOut) *errorOut = QStringLiteral("Failed to open Twine HTML: %1").arg(f.errorString());
            return false;
        }

        EntryCollector collector(out);
        const QString relPath = QDir(profile.gameDir).relativeFilePath(profile.targetPath);
        int replaced = 0, skipped = 0;
        const bool ok = streamPassages(f, nullptr, relPath, &collector, nullptr, cancelFlag, replaced, skipped, errorOut);
        out.elapsedMs = timer.elapsed();
        return ok;
    }

    bool apply(const engine::EngineProfile &profile,
               const MToolDictionary &dict,
               ApplyReport &outReport,
               const std::atomic<bool> &cancelFlag,
               QString *errorOut) const override
    {
        outReport = ApplyReport{};
        QFile f(profile.targetPath);
        if (!f.open(QIODevice::ReadOnly)) {
            outReport.error = QStringLiteral("Failed to open Twine HTML: %1").arg(f.errorString());
            if (errorOut) *errorOut = outReport.error;
            return false;
        }

        // First backup original HTML before streaming write to AtomicTempFile
        QString err;
        if (!agt::backup::backupPaths(profile.gameDir, {profile.targetPath}, &err)) {
            outReport.error = err;
            if (errorOut) *errorOut = err;
            return false;
        }

        agt::fs::AtomicTempFile sf(profile.targetPath);
        if (!sf.open()) {
            agt::backup::finishRestorePoint(profile.gameDir, QStringLiteral("离线翻译写回"), QStringLiteral("Offline translation apply"));
            outReport.error = QStringLiteral("Failed to open AtomicTempFile: %1").arg(sf.errorString());
            if (errorOut) *errorOut = outReport.error;
            return false;
        }

        const QString relPath = QDir(profile.gameDir).relativeFilePath(profile.targetPath);
        int replaced = 0, skipped = 0;
        const bool ok = streamPassages(f, &sf, relPath, nullptr, &dict, cancelFlag, replaced, skipped, &err);
        f.close();

        if (!ok) {
            sf.cancelWriting();
            agt::backup::finishRestorePoint(profile.gameDir, QStringLiteral("离线翻译写回"), QStringLiteral("Offline translation apply"));
            outReport.error = err;
            if (errorOut) *errorOut = err;
            return false;
        }

        if (replaced == 0) {
            sf.cancelWriting();
            agt::backup::finishRestorePoint(profile.gameDir, QStringLiteral("离线翻译写回"), QStringLiteral("Offline translation apply"));
            outReport.entriesSkipped = skipped;
            return true;
        }

        if (!sf.commit()) {
            agt::backup::finishRestorePoint(profile.gameDir, QStringLiteral("离线翻译写回"), QStringLiteral("Offline translation apply"));
            outReport.error = QStringLiteral("Failed to commit Twine HTML: %1").arg(sf.errorString());
            if (errorOut) *errorOut = outReport.error;
            return false;
        }

        agt::backup::finishRestorePoint(profile.gameDir, QStringLiteral("离线翻译写回"), QStringLiteral("Offline translation apply"));
        outReport.filesModified = 1;
        outReport.entriesReplaced = replaced;
        outReport.entriesSkipped = skipped;
        return true;
    }

private:
    // O(single passage) streaming scanner: processes 2MB chunks from QFile without loading 81MB DOM into RAM
    static bool streamPassages(QFile &inFile,
                               agt::fs::AtomicTempFile *outFile,
                               const QString &relPath,
                               EntryCollector *collector,
                               const MToolDictionary *dict,
                               const std::atomic<bool> &cancelFlag,
                               int &replaced,
                               int &skipped,
                               QString *errorOut)
    {
        static const QByteArray kOpenTag("<tw-passagedata");
        static const QByteArray kCloseTag("</tw-passagedata>");
        constexpr qint64 kChunkSize = 2 * 1024 * 1024;

        QByteArray buf;
        buf.reserve(int(kChunkSize + 65536));
        bool eof = false;

        auto writeOut = [&](const char *data, qint64 len) -> bool {
            if (!outFile || len <= 0) return true;
            if (outFile->write(data, len) != len) {
                if (errorOut) *errorOut = outFile->errorString();
                return false;
            }
            return true;
        };

        auto refill = [&]() {
            if (eof) return;
            const QByteArray chunk = inFile.read(kChunkSize);
            if (chunk.isEmpty()) {
                eof = true;
            } else {
                buf.append(chunk);
            }
        };

        while (true) {
            if (cancelFlag.load()) {
                if (errorOut) *errorOut = QStringLiteral("Cancelled");
                return false;
            }
            if (buf.size() < kOpenTag.size() && !eof) refill();

            const int openIdx = buf.indexOf(kOpenTag);
            if (openIdx < 0) {
                if (eof) {
                    if (!writeOut(buf.constData(), buf.size())) return false;
                    buf.clear();
                    break;
                }
                // Keep tail overlap of kOpenTag.size()-1 bytes in case tag spans chunk boundary
                const int keep = kOpenTag.size() - 1;
                const int flushLen = std::max(0, int(buf.size()) - keep);
                if (flushLen > 0) {
                    if (!writeOut(buf.constData(), flushLen)) return false;
                    buf.remove(0, flushLen);
                }
                refill();
                continue;
            }

            if (openIdx > 0) {
                if (!writeOut(buf.constData(), openIdx)) return false;
                buf.remove(0, openIdx);
            }

            // Ensure we have the end of <tw-passagedata ...>
            int gtIdx = buf.indexOf('>');
            while (gtIdx < 0 && !eof) {
                refill();
                gtIdx = buf.indexOf('>');
            }
            if (gtIdx < 0) {
                if (!writeOut(buf.constData(), buf.size())) return false;
                buf.clear();
                break;
            }

            // Ensure we have matching </tw-passagedata>
            int closeIdx = buf.indexOf(kCloseTag, gtIdx + 1);
            while (closeIdx < 0 && !eof) {
                refill();
                closeIdx = buf.indexOf(kCloseTag, gtIdx + 1);
                if (buf.size() > 64 * 1024 * 1024) break; // safety cap for corrupt huge unclosed tag
            }
            if (closeIdx < 0) {
                if (!writeOut(buf.constData(), buf.size())) return false;
                buf.clear();
                break;
            }

            const QByteArray openHeader = buf.left(gtIdx + 1);
            const QByteArray rawBody = buf.mid(gtIdx + 1, closeIdx - (gtIdx + 1));
            const int consumed = closeIdx + kCloseTag.size();

            const QString pName = extractHtmlAttr(openHeader, "name");
            const QString pTags = extractHtmlAttr(openHeader, "tags");

            if (!writeOut(openHeader.constData(), openHeader.size())) return false;

            if (!isSkippedSugarCubePassageTags(pTags) && !rawBody.isEmpty()) {
                const QString decoded = decodeHtmlEntities(QString::fromUtf8(rawBody));
                QString modified;
                const bool changed = processSugarCubePassage(
                    pName.isEmpty() ? QStringLiteral("passage") : pName,
                    relPath, decoded, collector, dict, modified, replaced, skipped);
                if (outFile) {
                    if (changed) {
                        const QByteArray enc = encodeHtmlEntities(modified).toUtf8();
                        if (!writeOut(enc.constData(), enc.size())) return false;
                    } else {
                        if (!writeOut(rawBody.constData(), rawBody.size())) return false;
                    }
                }
            } else {
                if (!writeOut(rawBody.constData(), rawBody.size())) return false;
            }

            if (!writeOut(kCloseTag.constData(), kCloseTag.size())) return false;
            buf.remove(0, consumed);
        }
        return true;
    }
};


} // namespace

const IOfflineTextCodec *twineHtmlCodec()
{
    static const TwineHtmlCodec kInstance;
    return &kInstance;
}

} // namespace workshop::detail
