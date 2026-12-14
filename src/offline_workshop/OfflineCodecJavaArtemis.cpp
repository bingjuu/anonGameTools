// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "detail/OfflineCodecHelpers.h"
#include "foundation/BackupStore.h"
#include "foundation/ArchiveUtil.h"
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>

#ifdef Q_OS_WIN
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace workshop::detail {
namespace {
// Codec 10: JavaXmlCodec (Loose res/**/*.xml CDATA & attributes + read-only .jar scan)
// =========================================================================

QString xmlUnescapeText(QString s)
{
    s.replace(QStringLiteral("&lt;"), QStringLiteral("<"));
    s.replace(QStringLiteral("&gt;"), QStringLiteral(">"));
    s.replace(QStringLiteral("&quot;"), QStringLiteral("\""));
    s.replace(QStringLiteral("&apos;"), QStringLiteral("'"));
    s.replace(QStringLiteral("&amp;"), QStringLiteral("&"));
    return s;
}

QString xmlEscapeAttr(QString s)
{
    s.replace(QStringLiteral("&"), QStringLiteral("&amp;"));
    s.replace(QStringLiteral("<"), QStringLiteral("&lt;"));
    s.replace(QStringLiteral(">"), QStringLiteral("&gt;"));
    s.replace(QStringLiteral("\""), QStringLiteral("&quot;"));
    return s;
}

QString xmlEscapeBody(QString s)
{
    s.replace(QStringLiteral("&"), QStringLiteral("&amp;"));
    s.replace(QStringLiteral("<"), QStringLiteral("&lt;"));
    s.replace(QStringLiteral(">"), QStringLiteral("&gt;"));
    return s;
}

bool processJavaXmlContent(const QByteArray &raw,
                           const QString &relPath,
                           EntryCollector *collector,
                           const MToolDictionary *dict,
                           QByteArray *outBytes,
                           int &replaced,
                           int &skipped)
{
    bool hadBom = false;
    const QByteArray clean = stripUtf8Bom(raw, &hadBom);
    const QString text = QString::fromUtf8(clean);

    // 1. Whitelisted text elements (CDATA or plain inner text without nested non-HTML element tags)
    // 2. Whitelisted value="..." attributes on <genericName value="..."/> and <description value="..."/>
    static const QRegularExpression kXmlRe(QString::fromLatin1(
        R"RE(<(htmlContent|dialogue|dialogueContent|responseTitle|responseTooltip|description|name|namePlural|determiner|title|content|tooltip|text|effectTooltip|attackName|attackDescription|applyText|removeText|ongoingText)(?:\s+[^>]*)?>\s*(?:<!\[CDATA\[([\s\S]*?)\]\]>|([^<]+))\s*</\1>|<(genericName|description)\b[^>]*?\bvalue="([^"]+)"[^>]*?/?>)RE"));

    QString rebuilt;
    int lastPos = 0;
    int idx = 0;
    auto it = kXmlRe.globalMatch(text);
    while (it.hasNext()) {
        const auto m = it.next();
        if (!m.captured(1).isEmpty()) {
            const QString tag = m.captured(1);
            const bool isCdata = !m.captured(2).isNull();
            const int capGrp = isCdata ? 2 : 3;
            const QString rawVal = m.captured(capGrp);
            const QString src = isCdata ? rawVal : xmlUnescapeText(rawVal.trimmed());
            if (hasTranslatableContent(src) && !looksLikeAssetOrCodeToken(src)) {
                const QString cat = (tag == QLatin1String("name") || tag == QLatin1String("namePlural"))
                    ? QStringLiteral("name")
                    : (tag == QLatin1String("description") ? QStringLiteral("description") : QStringLiteral("dialogue"));
                if (collector) collector->add(src, QStringLiteral("xml:%1#%2").arg(tag).arg(idx), cat, relPath);
                if (dict) {
                    QString tr;
                    if (dict->lookup(src, tr) && !tr.isEmpty() && tr != src) {
                        if (outBytes) {
                            rebuilt += text.mid(lastPos, m.capturedStart(capGrp) - lastPos);
                            QString safeTr = isCdata ? QString(tr).replace(QStringLiteral("]]>"), QStringLiteral("]]]]><![CDATA[>")) : xmlEscapeBody(tr);
                            rebuilt += safeTr;
                            lastPos = m.capturedEnd(capGrp);
                        }
                        ++replaced;
                    } else {
                        ++skipped;
                    }
                }
            }
        } else if (!m.captured(4).isEmpty()) {
            const QString tag = m.captured(4);
            const QString src = xmlUnescapeText(m.captured(5));
            if (hasTranslatableContent(src) && !looksLikeAssetOrCodeToken(src)) {
                if (collector) collector->add(src, QStringLiteral("xml:%1@value#%2").arg(tag).arg(idx), QStringLiteral("description"), relPath);
                if (dict) {
                    QString tr;
                    if (dict->lookup(src, tr) && !tr.isEmpty() && tr != src) {
                        if (outBytes) {
                            rebuilt += text.mid(lastPos, m.capturedStart(5) - lastPos);
                            rebuilt += xmlEscapeAttr(tr);
                            lastPos = m.capturedEnd(5);
                        }
                        ++replaced;
                    } else {
                        ++skipped;
                    }
                }
            }
        }
        ++idx;
    }

    if (outBytes && replaced > 0) {
        rebuilt += text.mid(lastPos);
        QByteArray bytes;
        if (hadBom) bytes.append("\xEF\xBB\xBF", 3);
        bytes.append(rebuilt.toUtf8());
        *outBytes = std::move(bytes);
    }
    return true;
}

QStringList collectLooseJavaXmlFiles(const QString &gameDir)
{
    QStringList files;
    const QString resDir = QDir(gameDir).filePath(QStringLiteral("res"));
    if (!QFileInfo(resDir).isDir()) return files;
    QDirIterator it(resDir, {QStringLiteral("*.xml")}, QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) files.append(it.next());
    std::sort(files.begin(), files.end(), [](const QString &a, const QString &b) {
        return a.compare(b, Qt::CaseInsensitive) < 0;
    });
    return files;
}

class JavaXmlCodec final : public IOfflineTextCodec {
public:
    QString codecId() const override { return QStringLiteral("java-xml"); }
    QString displayName(int lang) const override
    {
        return lang == 1 ? QStringLiteral("Java XML / JAR") : QStringLiteral("Java XML / JAR");
    }
    bool canHandle(const engine::EngineProfile &profile) const override
    {
        return matchesOfflineCodec(profile, codecId()) && !profile.gameDir.isEmpty();
    }

    bool extract(const engine::EngineProfile &profile,
                 ExtractionResult &out,
                 const std::atomic<bool> &cancelFlag,
                 QString *errorOut) const override
    {
        Q_UNUSED(errorOut);
        QElapsedTimer timer;
        timer.start();
        out = ExtractionResult{};
        out.codecId = codecId();

        EntryCollector collector(out);
        const QDir root(profile.gameDir);
        const QStringList looseXmls = collectLooseJavaXmlFiles(profile.gameDir);
        if (!looseXmls.isEmpty()) {
            out.supportsDirectApply = true;
            for (const QString &fp : looseXmls) {
                if (cancelFlag.load()) return false;
                QByteArray raw;
                if (!readAllBytes(fp, raw)) continue;
                int rep = 0, skip = 0;
                processJavaXmlContent(raw, root.relativeFilePath(fp), &collector, nullptr, nullptr, rep, skip);
            }
            out.elapsedMs = timer.elapsed();
            return true;
        }

        // Read-only .jar fallback when loose res/ directory is absent
        out.supportsDirectApply = false;
        out.applyDisabledReason = QStringLiteral(
            "未检测到散包 res/ XML，仅对 .jar 执行只读扫描；请解压 res/ 或改用原位文本钩子实时翻译 / "
            "No loose res/ XML found (packed .jar read-only scan); extract res/ or use in-place live text hook.");

        QStringList jars;
        for (const QString &fn : root.entryList({QStringLiteral("*.jar")}, QDir::Files, QDir::Name)) {
            jars.append(root.filePath(fn));
        }
        const QDir libDir(root.filePath(QStringLiteral("lib")));
        if (libDir.exists()) {
            for (const QString &fn : libDir.entryList({QStringLiteral("*.jar")}, QDir::Files, QDir::Name)) {
                jars.append(libDir.filePath(fn));
            }
        }
        for (const QString &jarPath : jars) {
            if (cancelFlag.load()) return false;
            agt::archive::ZipReader zip;
            if (!zip.openFile(jarPath)) continue;
            const QString jarName = QFileInfo(jarPath).fileName();
            for (const auto &e : zip.entries()) {
                if (cancelFlag.load()) return false;
                if (e.isDirectory) continue;
                const QString low = e.name.toLower();
                if (!low.endsWith(QStringLiteral(".xml")) && !low.endsWith(QStringLiteral(".properties"))) continue;
                QByteArray raw;
                if (!zip.readEntry(e, raw)) continue;
                const QString rel = jarName + QStringLiteral("!/") + e.name;
                if (low.endsWith(QStringLiteral(".xml"))) {
                    int rep = 0, skip = 0;
                    processJavaXmlContent(raw, rel, &collector, nullptr, nullptr, rep, skip);
                } else {
                    const QStringList lines = QString::fromUtf8(raw).split(QLatin1Char('\n'));
                    for (int li = 0; li < lines.size(); ++li) {
                        const QString ln = lines[li].trimmed();
                        if (ln.isEmpty() || ln.startsWith(QLatin1Char('#')) || ln.startsWith(QLatin1Char('!'))) continue;
                        const int eq = ln.indexOf(QLatin1Char('='));
                        if (eq > 0) {
                            const QString val = ln.mid(eq + 1).trimmed();
                            if (hasTranslatableContent(val) && !looksLikeAssetOrCodeToken(val)) {
                                collector.add(val, QStringLiteral("prop:%1").arg(ln.left(eq).trimmed()), QStringLiteral("ui"), rel);
                            }
                        }
                    }
                }
            }
        }
        out.elapsedMs = timer.elapsed();
        return true;
    }

    bool apply(const engine::EngineProfile &profile,
               const MToolDictionary &dict,
               ApplyReport &outReport,
               const std::atomic<bool> &cancelFlag,
               QString *errorOut) const override
    {
        outReport = ApplyReport{};
        const QStringList looseXmls = collectLooseJavaXmlFiles(profile.gameDir);
        if (looseXmls.isEmpty()) {
            outReport.error = QStringLiteral("No loose res/**/*.xml files available for direct apply");
            if (errorOut) *errorOut = outReport.error;
            return false;
        }

        const QDir root(profile.gameDir);
        QVector<QPair<QString, QByteArray>> pending;
        QStringList touched;
        for (const QString &fp : looseXmls) {
            if (cancelFlag.load()) {
                outReport.error = QStringLiteral("Cancelled");
                if (errorOut) *errorOut = outReport.error;
                return false;
            }
            QByteArray raw;
            if (!readAllBytes(fp, raw)) continue;
            int rep = 0, skip = 0;
            QByteArray mutated;
            processJavaXmlContent(raw, root.relativeFilePath(fp), nullptr, &dict, &mutated, rep, skip);
            outReport.entriesSkipped += skip;
            if (rep > 0 && !mutated.isEmpty()) {
                pending.push_back({fp, std::move(mutated)});
                touched.append(fp);
                outReport.entriesReplaced += rep;
            }
        }
        if (pending.isEmpty()) return true;

        QString err;
        if (!agt::backup::backupPaths(profile.gameDir, touched, &err)) {
            outReport.error = err;
            if (errorOut) *errorOut = err;
            return false;
        }
        for (const auto &w : pending) {
            if (!writeAtomicBytes(w.first, w.second, &err)) {
                agt::backup::finishRestorePoint(profile.gameDir, QStringLiteral("离线翻译写回 (Java XML)"), QStringLiteral("Offline translation apply (Java XML)"));
                outReport.error = err;
                if (errorOut) *errorOut = err;
                return false;
            }
            ++outReport.filesModified;
        }
        agt::backup::finishRestorePoint(profile.gameDir, QStringLiteral("离线翻译写回 (Java XML)"), QStringLiteral("Offline translation apply (Java XML)"));
        return true;
    }
};

// =========================================================================
// Codec 11: ArtemisScriptCodec (Loose scenario/**/*.{iet,ast,ks})
// =========================================================================

struct DecodedScriptText {
    QString text;
    bool hadBom = false;
    bool isShiftJis = false;
    bool useCrlf = false;
};

DecodedScriptText decodeScriptBytes(const QByteArray &raw)
{
    DecodedScriptText res;
    QByteArray clean = stripUtf8Bom(raw, &res.hadBom);
    res.useCrlf = clean.contains("\r\n");

    if (res.hadBom || clean.isEmpty()) {
        res.text = QString::fromUtf8(clean);
        return res;
    }
#ifdef Q_OS_WIN
    const int utf8Len = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, clean.constData(), int(clean.size()), nullptr, 0);
    if (utf8Len > 0) {
        res.text = QString::fromUtf8(clean);
        return res;
    }
    const int sjisLen = MultiByteToWideChar(932u, 0, clean.constData(), int(clean.size()), nullptr, 0);
    if (sjisLen > 0) {
        std::wstring wide(size_t(sjisLen), L'\0');
        MultiByteToWideChar(932u, 0, clean.constData(), int(clean.size()), wide.data(), sjisLen);
        res.text = QString::fromWCharArray(wide.data(), sjisLen);
        res.isShiftJis = true;
        return res;
    }
#endif
    res.text = QString::fromUtf8(clean);
    return res;
}

QByteArray encodeScriptBytes(const QString &text, const DecodedScriptText &meta)
{
    QString normalized = text;
    normalized.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    if (meta.useCrlf) normalized.replace(QStringLiteral("\n"), QStringLiteral("\r\n"));

    QByteArray out;
    if (meta.hadBom) out.append("\xEF\xBB\xBF", 3);
#ifdef Q_OS_WIN
    if (meta.isShiftJis && !meta.hadBom) {
        const std::wstring wide = normalized.toStdWString();
        BOOL usedDefault = FALSE;
        const int sz = WideCharToMultiByte(932u, WC_NO_BEST_FIT_CHARS, wide.data(), int(wide.size()), nullptr, 0, nullptr, &usedDefault);
        if (sz > 0 && !usedDefault) {
            QByteArray sjis(sz, '\0');
            BOOL usedDefault2 = FALSE;
            const int written = WideCharToMultiByte(932u, WC_NO_BEST_FIT_CHARS, wide.data(), int(wide.size()), sjis.data(), sz, nullptr, &usedDefault2);
            if (written == sz && !usedDefault2) {
                return sjis;
            }
        }
        // Unrepresentable characters in CP932 (e.g. Simplified Chinese): fall back cleanly to UTF-8 with BOM
        out.append("\xEF\xBB\xBF", 3);
        out.append(normalized.toUtf8());
        return out;
    }
#endif
    out.append(normalized.toUtf8());
    return out;
}

bool isPureTagLine(const QString &trimmed)
{
    if (trimmed.isEmpty()) return true;
    int depth = 0;
    for (const QChar c : trimmed) {
        if (c == QLatin1Char('[')) {
            ++depth;
        } else if (c == QLatin1Char(']')) {
            if (depth > 0) --depth;
        } else if (depth == 0 && !c.isSpace()) {
            return false;
        }
    }
    return true;
}

bool processArtemisIetOrKs(const QByteArray &raw,
                           const QString &relPath,
                           EntryCollector *collector,
                           const MToolDictionary *dict,
                           QByteArray *outBytes,
                           int &replaced,
                           int &skipped)
{
    const DecodedScriptText dec = decodeScriptBytes(raw);
    QString norm = dec.text;
    norm.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    QStringList lines = norm.split(QLatin1Char('\n'));

    for (int i = 0; i < lines.size(); ++i) {
        const QString &ln = lines[i];
        const QString trimmed = ln.trimmed();
        if (trimmed.isEmpty()
            || trimmed.startsWith(QStringLiteral("//"))
            || trimmed.startsWith(QLatin1Char(';'))
            || trimmed.startsWith(QLatin1Char('#'))
            || trimmed.startsWith(QLatin1Char('*'))
            || trimmed.startsWith(QLatin1Char('@'))
            || isPureTagLine(trimmed)) {
            continue;
        }
        // Strip bracketed tags just to verify non-tag visible letters exist
        static const QRegularExpression kStripTags(QStringLiteral("\\[[^\\]]*\\]"));
        const QString visible = QString(trimmed).remove(kStripTags).trimmed();
        if (!hasTranslatableContent(visible)) continue;

        if (collector) {
            collector->add(trimmed, QStringLiteral("line:%1").arg(i + 1), QStringLiteral("dialogue"), relPath);
        }
        if (dict) {
            QString tr;
            if (dict->lookup(trimmed, tr) && !tr.isEmpty() && tr != trimmed) {
                // Preserve original leading indentation
                int lead = 0;
                while (lead < ln.size() && ln[lead].isSpace()) ++lead;
                lines[i] = ln.left(lead) + tr;
                ++replaced;
            } else {
                ++skipped;
            }
        }
    }

    if (outBytes && replaced > 0) {
        *outBytes = encodeScriptBytes(lines.join(QLatin1Char('\n')), dec);
    }
    return true;
}

bool processArtemisAstLua(const QByteArray &raw,
                          const QString &relPath,
                          EntryCollector *collector,
                          const MToolDictionary *dict,
                          QByteArray *outBytes,
                          int &replaced,
                          int &skipped)
{
    const DecodedScriptText dec = decodeScriptBytes(raw);
    const QString &s = dec.text;
    const int n = s.size();

    // Scan Lua tables tracking whether we are inside a text/ja/en/zh/name/select table block
    QString rebuilt;
    int lastCopy = 0;
    int braceDepth = 0;
    int textScopeDepth = -1;
    QString lastIdent;
    int litIdx = 0;

    static const QSet<QString> kTextTableKeys = {
        QStringLiteral("text"), QStringLiteral("ja"), QStringLiteral("en"),
        QStringLiteral("zh"), QStringLiteral("cn"), QStringLiteral("name"),
        QStringLiteral("select")
    };
    static const QSet<QString> kSkipValueKeys = {
        QStringLiteral("file"), QStringLiteral("vo"), QStringLiteral("ch"),
        QStringLiteral("id"), QStringLiteral("label"), QStringLiteral("path"),
        QStringLiteral("mode"), QStringLiteral("type"), QStringLiteral("cond")
    };

    QString pendingAssignKey;
    for (int i = 0; i < n; ) {
        const QChar c = s[i];
        // Lua line comment --...
        if (c == QLatin1Char('-') && i + 1 < n && s[i + 1] == QLatin1Char('-')) {
            if (i + 3 < n && s[i + 2] == QLatin1Char('[') && s[i + 3] == QLatin1Char('[')) {
                const int end = s.indexOf(QStringLiteral("]]"), i + 4);
                i = (end < 0) ? n : (end + 2);
            } else {
                const int nl = s.indexOf(QLatin1Char('\n'), i + 2);
                i = (nl < 0) ? n : (nl + 1);
            }
            continue;
        }
        if (c == QLatin1Char('{')) {
            ++braceDepth;
            if (textScopeDepth < 0 && kTextTableKeys.contains(pendingAssignKey.toLower())) {
                textScopeDepth = braceDepth;
            }
            pendingAssignKey.clear();
            ++i;
            continue;
        }
        if (c == QLatin1Char('}')) {
            if (braceDepth == textScopeDepth) textScopeDepth = -1;
            if (braceDepth > 0) --braceDepth;
            pendingAssignKey.clear();
            ++i;
            continue;
        }
        if (c == QLatin1Char('=')) {
            pendingAssignKey = lastIdent;
            ++i;
            continue;
        }
        if (c == QLatin1Char(',') || c == QLatin1Char(';')) {
            pendingAssignKey.clear();
            ++i;
            continue;
        }
        if (c.isLetter() || c == QLatin1Char('_')) {
            int j = i + 1;
            while (j < n && (s[j].isLetterOrNumber() || s[j] == QLatin1Char('_'))) ++j;
            lastIdent = s.mid(i, j - i);
            i = j;
            continue;
        }
        if (c == QLatin1Char('"') || c == QLatin1Char('\'')) {
            const QChar q = c;
            int j = i + 1;
            while (j < n) {
                if (s[j] == QLatin1Char('\\') && j + 1 < n) { j += 2; continue; }
                if (s[j] == q) break;
                ++j;
            }
            if (j >= n) break;
            const QString inner = s.mid(i + 1, j - i - 1);
            const QString val = unescapeCQuoted(inner);
            const bool allowedKey = !kSkipValueKeys.contains(pendingAssignKey.toLower());
            if (textScopeDepth >= 0 && allowedKey && hasTranslatableContent(val) && !looksLikeAssetOrCodeToken(val)) {
                if (collector) {
                    collector->add(val, QStringLiteral("ast#%1").arg(litIdx), QStringLiteral("dialogue"), relPath);
                }
                if (dict) {
                    QString tr;
                    if (dict->lookup(val, tr) && !tr.isEmpty() && tr != val) {
                        if (outBytes) {
                            rebuilt += s.mid(lastCopy, (i + 1) - lastCopy);
                            rebuilt += escapeCQuoted(tr, q);
                            lastCopy = j;
                        }
                        ++replaced;
                    } else {
                        ++skipped;
                    }
                }
            }
            ++litIdx;
            pendingAssignKey.clear();
            i = j + 1;
            continue;
        }
        ++i;
    }

    if (outBytes && replaced > 0) {
        rebuilt += s.mid(lastCopy);
        *outBytes = encodeScriptBytes(rebuilt, dec);
    }
    return true;
}

QStringList collectLooseArtemisScripts(const QString &gameDir)
{
    QStringList out;
    const QStringList exts = {QStringLiteral("*.iet"), QStringLiteral("*.ast"), QStringLiteral("*.ks")};
    const QString scenarioDir = QDir(gameDir).filePath(QStringLiteral("scenario"));
    if (QFileInfo(scenarioDir).isDir()) {
        QDirIterator it(scenarioDir, exts, QDir::Files, QDirIterator::Subdirectories);
        while (it.hasNext()) out.append(it.next());
    } else {
        const QDir root(gameDir);
        for (const QString &fn : root.entryList(exts, QDir::Files, QDir::Name)) {
            out.append(root.filePath(fn));
        }
    }
    std::sort(out.begin(), out.end(), [](const QString &a, const QString &b) {
        return a.compare(b, Qt::CaseInsensitive) < 0;
    });
    return out;
}

class ArtemisScriptCodec final : public IOfflineTextCodec {
public:
    QString codecId() const override { return QStringLiteral("artemis-script"); }
    QString displayName(int lang) const override
    {
        return lang == 1 ? QStringLiteral("Artemis 脚本 (.iet / .ast / .ks)") : QStringLiteral("Artemis Scripts (.iet / .ast / .ks)");
    }
    bool canHandle(const engine::EngineProfile &profile) const override
    {
        return matchesOfflineCodec(profile, codecId()) && !profile.gameDir.isEmpty();
    }

    bool extract(const engine::EngineProfile &profile,
                 ExtractionResult &out,
                 const std::atomic<bool> &cancelFlag,
                 QString *errorOut) const override
    {
        Q_UNUSED(errorOut);
        QElapsedTimer timer;
        timer.start();
        out = ExtractionResult{};
        out.codecId = codecId();

        const QStringList files = collectLooseArtemisScripts(profile.gameDir);
        if (files.isEmpty()) {
            out.supportsDirectApply = false;
            out.applyDisabledReason = QStringLiteral(
                "未发现散包 scenario/ 脚本（仅检测到封包 .pfs），请改用原位文本钩子实时翻译 / "
                "No loose scenario/ scripts found (.pfs archive only); use in-place live text hook instead.");
            out.elapsedMs = timer.elapsed();
            return true;
        }

        out.supportsDirectApply = true;
        EntryCollector collector(out);
        const QDir root(profile.gameDir);
        for (const QString &fp : files) {
            if (cancelFlag.load()) return false;
            QByteArray raw;
            if (!readAllBytes(fp, raw)) continue;
            const QString rel = root.relativeFilePath(fp);
            int rep = 0, skip = 0;
            if (fp.endsWith(QStringLiteral(".ast"), Qt::CaseInsensitive)) {
                processArtemisAstLua(raw, rel, &collector, nullptr, nullptr, rep, skip);
            } else {
                processArtemisIetOrKs(raw, rel, &collector, nullptr, nullptr, rep, skip);
            }
        }
        out.elapsedMs = timer.elapsed();
        return true;
    }

    bool apply(const engine::EngineProfile &profile,
               const MToolDictionary &dict,
               ApplyReport &outReport,
               const std::atomic<bool> &cancelFlag,
               QString *errorOut) const override
    {
        outReport = ApplyReport{};
        const QStringList files = collectLooseArtemisScripts(profile.gameDir);
        if (files.isEmpty()) {
            outReport.error = QStringLiteral("No loose Artemis scripts found for direct apply");
            if (errorOut) *errorOut = outReport.error;
            return false;
        }

        const QDir root(profile.gameDir);
        QVector<QPair<QString, QByteArray>> pending;
        QStringList touched;
        for (const QString &fp : files) {
            if (cancelFlag.load()) {
                outReport.error = QStringLiteral("Cancelled");
                if (errorOut) *errorOut = outReport.error;
                return false;
            }
            QByteArray raw;
            if (!readAllBytes(fp, raw)) continue;
            const QString rel = root.relativeFilePath(fp);
            int rep = 0, skip = 0;
            QByteArray mutated;
            if (fp.endsWith(QStringLiteral(".ast"), Qt::CaseInsensitive)) {
                processArtemisAstLua(raw, rel, nullptr, &dict, &mutated, rep, skip);
            } else {
                processArtemisIetOrKs(raw, rel, nullptr, &dict, &mutated, rep, skip);
            }
            outReport.entriesSkipped += skip;
            if (rep > 0 && !mutated.isEmpty()) {
                pending.push_back({fp, std::move(mutated)});
                touched.append(fp);
                outReport.entriesReplaced += rep;
            }
        }
        if (pending.isEmpty()) return true;

        QString err;
        if (!agt::backup::backupPaths(profile.gameDir, touched, &err)) {
            outReport.error = err;
            if (errorOut) *errorOut = err;
            return false;
        }
        for (const auto &w : pending) {
            if (!writeAtomicBytes(w.first, w.second, &err)) {
                agt::backup::finishRestorePoint(profile.gameDir, QStringLiteral("离线翻译写回 (Artemis)"), QStringLiteral("Offline translation apply (Artemis)"));
                outReport.error = err;
                if (errorOut) *errorOut = err;
                return false;
            }
            ++outReport.filesModified;
        }
        agt::backup::finishRestorePoint(profile.gameDir, QStringLiteral("离线翻译写回 (Artemis)"), QStringLiteral("Offline translation apply (Artemis)"));
        return true;
    }
};


} // namespace

const IOfflineTextCodec *javaXmlCodec()
{
    static const JavaXmlCodec kInstance;
    return &kInstance;
}

const IOfflineTextCodec *artemisScriptCodec()
{
    static const ArtemisScriptCodec kInstance;
    return &kInstance;
}

} // namespace workshop::detail
