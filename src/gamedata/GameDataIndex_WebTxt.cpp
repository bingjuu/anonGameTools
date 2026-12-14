#include "detail/GameDataIndexInternal.h"

#include "detect/EngineDescriptor.h"
#include "json.hpp"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QSet>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <string>
#include <string_view>
#include <unordered_map>

namespace gamedata {
namespace detail {
namespace {

using Json = nlohmann::json;

// =========================================================================
// Engine 3: Twine / SugarCube HTML (O(1)-buffer streaming chunked scanner)
// =========================================================================
QString unescapeHtmlSimple(std::string_view sv)
{
    std::string out;
    out.reserve(sv.size());
    for (size_t i = 0; i < sv.size(); ++i) {
        if (sv[i] == '&') {
            if (sv.substr(i, 4) == "&lt;") { out.push_back('<'); i += 3; continue; }
            if (sv.substr(i, 4) == "&gt;") { out.push_back('>'); i += 3; continue; }
            if (sv.substr(i, 5) == "&amp;") { out.push_back('&'); i += 4; continue; }
            if (sv.substr(i, 6) == "&quot;") { out.push_back('"'); i += 5; continue; }
            if (sv.substr(i, 5) == "&#39;") { out.push_back('\''); i += 4; continue; }
        }
        out.push_back(sv[i]);
    }
    return QString::fromUtf8(out.data(), static_cast<int>(out.size()));
}

bool extractHtmlAttr(std::string_view tag, std::string_view attrName, std::string_view &outVal)
{
    size_t pos = 0;
    while (pos < tag.size()) {
        const size_t found = tag.find(attrName, pos);
        if (found == std::string_view::npos) return false;
        const bool boundaryOk = (found == 0 || std::isspace(static_cast<unsigned char>(tag[found - 1])));
        const size_t after = found + attrName.size();
        if (boundaryOk && after + 1 < tag.size() && tag[after] == '=' && tag[after + 1] == '"') {
            const size_t valStart = after + 2;
            const size_t valEnd = tag.find('"', valStart);
            if (valEnd == std::string_view::npos) return false;
            outVal = tag.substr(valStart, valEnd - valStart);
            return true;
        }
        pos = found + 1;
    }
    return false;
}

inline bool isIdentChar(char c)
{
    const unsigned char u = static_cast<unsigned char>(c);
    return std::isalnum(u) || c == '_';
}

struct AsarEntry {
    QString path;
    uint64_t offset = 0;
    uint64_t size = 0;
};

void collectAsarKsEntries(const Json &node,
                          const QString &prefix,
                          uint64_t baseOffset,
                          uint64_t fileSize,
                          QVector<AsarEntry> &out,
                          int depth = 0)
{
    if (depth > 32 || !node.is_object() || out.size() >= 10000) return;
    const auto fit = node.find("files");
    if (fit == node.end() || !fit->is_object()) return;
    for (auto it = fit->begin(); it != fit->end(); ++it) {
        const QString name = QString::fromUtf8(it.key().data(), static_cast<int>(it.key().size()));
        const QString rel = prefix.isEmpty() ? name : (prefix + QLatin1Char('/') + name);
        const Json &val = it.value();
        if (!val.is_object()) continue;
        if (val.contains("files")) {
            collectAsarKsEntries(val, rel, baseOffset, fileSize, out, depth + 1);
        } else if (rel.endsWith(QStringLiteral(".ks"), Qt::CaseInsensitive)) {
            if (val.contains("unpacked") && val["unpacked"].is_boolean() && val["unpacked"].get<bool>()) continue;
            uint64_t sz = 0;
            if (val.contains("size") && val["size"].is_number_unsigned()) {
                sz = val["size"].get<uint64_t>();
            }
            if (sz > 16u * 1024u * 1024u) continue;

            uint64_t off = 0;
            bool hasValidOffset = false;
            if (val.contains("offset")) {
                if (val["offset"].is_string()) {
                    bool ok = false;
                    const QString offStr = QString::fromStdString(val["offset"].get<std::string>()).trimmed();
                    if (!offStr.startsWith(QLatin1Char('-'))) {
                        off = offStr.toULongLong(&ok);
                        hasValidOffset = ok;
                    }
                } else if (val["offset"].is_number_unsigned()) {
                    off = val["offset"].get<uint64_t>();
                    hasValidOffset = true;
                }
            }
            if (sz > 0 && !hasValidOffset) continue;
            if (baseOffset > fileSize) continue;
            const uint64_t avail = fileSize - baseOffset;
            if (off > avail || sz > avail - off) continue;
            out.push_back(AsarEntry{rel, baseOffset + off, sz});
        }
    }
}

void scanTyranoScript(const QString &relPath,
                      const QByteArray &rawBytes,
                      GameDatabase &db,
                      HintCollector &hints,
                      std::unordered_map<std::string, int> &varIdMap)
{
    auto internTyranoVar = [&](std::string_view vname) -> int {
        std::string key(vname);
        auto it = varIdMap.find(key);
        if (it != varIdMap.end()) return it->second;
        const int id = db.variables.size() + 1;
        const QString qv = QString::fromUtf8(key.data(), static_cast<int>(key.size()));
        db.variables.push_back(NamedEntry{id, qv, {}, QStringLiteral("tyrano"), {}});
        varIdMap.emplace(std::move(key), id);
        hints.consider(QStringLiteral("variable"), qv, qv, qv, QStringLiteral("Tyrano variable %1 (%2)").arg(qv, relPath));
        return id;
    };

    auto extractVarsFromExpr = [&](std::string_view expr, bool isCond, EventSummary &ev) {
        size_t i = 0;
        while (i + 2 < expr.size()) {
            size_t prefLen = 0;
            if (expr[i] == 'f' && expr[i + 1] == '.') {
                if (i == 0 || !isIdentChar(expr[i - 1])) prefLen = 2;
            } else if ((expr[i] == 's' || expr[i] == 't') && expr[i + 1] == 'f' && expr[i + 2] == '.') {
                if (i == 0 || !isIdentChar(expr[i - 1])) prefLen = 3;
            }
            if (prefLen == 0) {
                ++i;
                continue;
            }
            size_t k = i + prefLen;
            while (k < expr.size() && (isIdentChar(expr[k]) || expr[k] == '.')) ++k;
            if (k > i + prefLen) {
                const std::string_view vname = expr.substr(i, k - i);
                const int vid = internTyranoVar(vname);
                const QString qv = QString::fromUtf8(vname.data(), static_cast<int>(vname.size()));
                // Peek ahead for assignment '=' (not '==')
                size_t p = k;
                while (p < expr.size() && std::isspace(static_cast<unsigned char>(expr[p]))) ++p;
                bool isAssign = false;
                if (!isCond && p < expr.size()) {
                    if (expr[p] == '=' && (p + 1 >= expr.size() || expr[p + 1] != '=')) isAssign = true;
                    else if (p + 1 < expr.size() && (expr[p] == '+' || expr[p] == '-' || expr[p] == '*' || expr[p] == '/')
                             && (expr[p + 1] == '=' || expr[p + 1] == expr[p])) isAssign = true;
                }
                const QString snippet = QString::fromUtf8(expr.data(), static_cast<int>(std::min<size_t>(expr.size(), 100))).trimmed();
                if (isAssign) {
                    if (ev.mutations.size() < 48) {
                        ev.mutations.push_back(MutationRef{QStringLiteral("variable"), vid, qv, QStringLiteral("eval"), snippet});
                    }
                    addVariableRef(db, vid, ev, QStringLiteral("mutation"), snippet);
                } else {
                    if (ev.conditions.size() < 48) {
                        ev.conditions.push_back(ConditionRef{QStringLiteral("variable"), vid, qv,
                                                             isCond ? QStringLiteral("if") : QStringLiteral("read"), snippet});
                    }
                    addVariableRef(db, vid, ev, QStringLiteral("condition"), snippet);
                }
                i = k;
            } else {
                ++i;
            }
        }
    };

    auto extractTagAttr = [](std::string_view tag, std::string_view attr) -> std::string_view {
        size_t pos = 0;
        while (pos < tag.size()) {
            const size_t f = tag.find(attr, pos);
            if (f == std::string_view::npos) return {};
            const bool okPrev = (f == 0 || std::isspace(static_cast<unsigned char>(tag[f - 1])));
            size_t p = f + attr.size();
            while (p < tag.size() && std::isspace(static_cast<unsigned char>(tag[p]))) ++p;
            if (okPrev && p < tag.size() && tag[p] == '=') {
                ++p;
                while (p < tag.size() && std::isspace(static_cast<unsigned char>(tag[p]))) ++p;
                if (p < tag.size() && (tag[p] == '"' || tag[p] == '\'')) {
                    const char q = tag[p++];
                    const size_t end = tag.find(q, p);
                    if (end != std::string_view::npos) return tag.substr(p, end - p);
                } else {
                    size_t end = p;
                    while (end < tag.size() && !std::isspace(static_cast<unsigned char>(tag[end])) && tag[end] != ']') ++end;
                    return tag.substr(p, end - p);
                }
            }
            pos = f + 1;
        }
        return {};
    };

    EventSummary currentEv;
    QSet<QString> currentSeenPictures;
    currentEv.id = QStringLiteral("KS:") + relPath;
    currentEv.name = QFileInfo(relPath).fileName();
    currentEv.location = relPath;

    auto flushEvent = [&]() {
        if (!currentEv.conditions.isEmpty() || !currentEv.mutations.isEmpty()
            || !currentEv.pictureNames.isEmpty() || !currentEv.scriptSnippets.isEmpty()
            || currentEv.id.contains(QLatin1Char('*'))) {
            db.events.push_back(std::move(currentEv));
        }
        currentSeenPictures.clear();
    };

    const std::string_view text(rawBytes.constData(), static_cast<size_t>(rawBytes.size()));
    bool inScript = false;
    size_t lineStart = 0;
    while (lineStart < text.size()) {
        size_t lineEnd = text.find('\n', lineStart);
        if (lineEnd == std::string_view::npos) lineEnd = text.size();
        std::string_view line = text.substr(lineStart, lineEnd - lineStart);
        lineStart = (lineEnd < text.size()) ? (lineEnd + 1) : text.size();
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.remove_suffix(1);
        while (!line.empty() && (line.front() == ' ' || line.front() == '\t')) line.remove_prefix(1);
        if (line.empty() || line.front() == ';') continue;

        if (inScript) {
            if (line.find("[endscript]") != std::string_view::npos || line == "@endscript") {
                inScript = false;
                continue;
            }
            extractVarsFromExpr(line, false, currentEv);
            const QString qline = QString::fromUtf8(line.data(), static_cast<int>(std::min<size_t>(line.size(), 160)));
            hints.consider(QStringLiteral("script"), currentEv.id + QStringLiteral(":iscript"), currentEv.name, qline,
                           QStringLiteral("iscript in %1: %2").arg(relPath, qline));
            continue;
        }

        if (line.front() == '*') {
            flushEvent();
            const size_t pipe = line.find('|');
            const std::string_view lbl = line.substr(1, pipe == std::string_view::npos ? (line.size() - 1) : (pipe - 1));
            const QString qlbl = QString::fromUtf8(lbl.data(), static_cast<int>(lbl.size())).trimmed();
            currentEv = EventSummary{};
            currentEv.id = QStringLiteral("KS:%1*%2").arg(relPath, qlbl);
            currentEv.name = QStringLiteral("*") + qlbl;
            currentEv.location = relPath;
            hints.consider(QStringLiteral("label"), currentEv.id, currentEv.name, currentEv.name,
                           QStringLiteral("Tyrano label %1 in %2").arg(currentEv.name, relPath));
            continue;
        }

        if (line == "[iscript]" || line == "@iscript") {
            inScript = true;
            continue;
        }

        // Scan inline [tag ...] or @tag ...
        auto handleTag = [&](std::string_view tag) {
            if (tag.empty()) return;
            size_t sp = 0;
            while (sp < tag.size() && !std::isspace(static_cast<unsigned char>(tag[sp]))) ++sp;
            const std::string_view cmd = tag.substr(0, sp);
            if (cmd == "iscript") {
                inScript = true;
            } else if (cmd == "eval") {
                const auto exp = extractTagAttr(tag, "exp");
                if (!exp.empty()) extractVarsFromExpr(exp, false, currentEv);
            } else if (cmd == "if" || cmd == "elsif") {
                const auto exp = extractTagAttr(tag, "exp");
                if (!exp.empty()) extractVarsFromExpr(exp, true, currentEv);
            } else if (cmd == "image" || cmd == "chara_show" || cmd == "chara_mod" || cmd == "bg") {
                const auto storage = extractTagAttr(tag, "storage");
                if (!storage.empty()) {
                    const QString qpic = QString::fromUtf8(storage.data(), static_cast<int>(storage.size()));
                    if (currentEv.pictureNames.size() < 32 && !currentSeenPictures.contains(qpic)) {
                        currentSeenPictures.insert(qpic);
                        currentEv.pictureNames.push_back(qpic);
                    }
                    hints.consider(QStringLiteral("picture"), qpic, qpic, qpic,
                                   QStringLiteral("Tyrano [%1] in %2").arg(QString::fromLatin1(cmd.data(), int(cmd.size())), relPath));
                }
            } else if (cmd == "filter") {
                const QString qtag = QString::fromUtf8(tag.data(), static_cast<int>(std::min<size_t>(tag.size(), 120)));
                hints.consider(QStringLiteral("script"), currentEv.id + QStringLiteral(":filter"),
                               QStringLiteral("filter"), qtag,
                               QStringLiteral("Tyrano [filter] in %1: %2").arg(relPath, qtag));
            }
        };

        if (line.front() == '@') {
            handleTag(line.substr(1));
            continue;
        }

        size_t p = 0;
        while (p < line.size()) {
            const size_t lb = line.find('[', p);
            if (lb == std::string_view::npos) break;
            const size_t rb = line.find(']', lb + 1);
            if (rb == std::string_view::npos) break;
            handleTag(line.substr(lb + 1, rb - lb - 1));
            p = rb + 1;
        }
    }
    flushEvent();
}

} // namespace

void parseTwineSugarCube(const engine::EngineProfile &profile, GameDatabase &db)
{
    QString htmlPath;
    if (QFileInfo::exists(profile.targetPath)
        && (profile.targetPath.endsWith(QStringLiteral(".html"), Qt::CaseInsensitive)
            || profile.targetPath.endsWith(QStringLiteral(".htm"), Qt::CaseInsensitive))) {
        htmlPath = profile.targetPath;
    } else {
        const QDir dir(profile.gameDir);
        qint64 bestSize = -1;
        for (const QFileInfo &fi : dir.entryInfoList({QStringLiteral("*.html"), QStringLiteral("*.htm")}, QDir::Files)) {
            if (fi.size() > bestSize) {
                bestSize = fi.size();
                htmlPath = fi.absoluteFilePath();
            }
        }
    }
    if (htmlPath.isEmpty()) {
        db.warnings.push_back(QStringLiteral("No HTML story file found for SugarCube pre-parser"));
        return;
    }

    QFile f(htmlPath);
    if (!f.open(QIODevice::ReadOnly)) {
        db.warnings.push_back(QStringLiteral("Failed to open HTML story: %1").arg(htmlPath));
        return;
    }

    HintCollector hints(db);
    std::unordered_map<std::string, int> varIdMap;
    varIdMap.reserve(4096);

    auto internVar = [&](std::string_view varName) -> int {
        std::string key(varName);
        auto it = varIdMap.find(key);
        if (it != varIdMap.end()) return it->second;
        const int id = db.variables.size() + 1;
        const QString qname = QString::fromUtf8(key.data(), static_cast<int>(key.size()));
        db.variables.push_back(NamedEntry{id, qname, {}, QStringLiteral("sugarcube"), {}});
        varIdMap.emplace(std::move(key), id);
        hints.consider(QStringLiteral("variable"), qname, qname, qname, QStringLiteral("SugarCube variable %1").arg(qname));
        return id;
    };

    auto scanPassage = [&](std::string_view openTag, std::string_view body) {
        std::string_view pidSv, nameSv, tagsSv;
        if (!extractHtmlAttr(openTag, "pid", pidSv)) return;
        extractHtmlAttr(openTag, "name", nameSv);
        extractHtmlAttr(openTag, "tags", tagsSv);

        EventSummary ev;
        ev.id = QStringLiteral("P:") + unescapeHtmlSimple(pidSv);
        ev.name = unescapeHtmlSimple(nameSv);
        ev.location = tagsSv.empty() ? QStringLiteral("passage") : unescapeHtmlSimple(tagsSv);

        if (!ev.name.isEmpty()) {
            hints.consider(QStringLiteral("passage"), ev.id, ev.name, ev.name + QLatin1Char(' ') + ev.location,
                           QStringLiteral("Passage %1 [%2]").arg(ev.name, ev.location));
        }

        // Scan SugarCube macros linearly: supports both literal <<...>> and HTML-escaped &lt;&lt;...&gt;&gt;
        size_t pos = 0;
        const size_t n = body.size();
        while (pos + 4 < n) {
            size_t openLen = 0;
            bool escaped = false;
            size_t start = std::string_view::npos;
            for (size_t i = pos; i + 1 < n; ++i) {
                if (body[i] == '<' && body[i + 1] == '<') {
                    start = i;
                    openLen = 2;
                    escaped = false;
                    break;
                }
                if (body[i] == '&' && i + 7 < n && body.substr(i, 8) == "&lt;&lt;") {
                    start = i;
                    openLen = 8;
                    escaped = true;
                    break;
                }
            }
            if (start == std::string_view::npos) break;
            const size_t contentStart = start + openLen;
            const size_t closePos = escaped ? body.find("&gt;&gt;", contentStart) : body.find(">>", contentStart);
            if (closePos == std::string_view::npos) break;
            pos = closePos + (escaped ? 8 : 2);

            std::string_view macro = body.substr(contentStart, closePos - contentStart);
            while (!macro.empty() && std::isspace(static_cast<unsigned char>(macro.front()))) macro.remove_prefix(1);
            if (macro.size() < 3) continue;

            bool isSet = false;
            bool isIf = false;
            size_t exprOff = 0;
            if (macro.size() > 4 && (macro.substr(0, 4) == "set " || macro.substr(0, 4) == "run ")) {
                isSet = true;
                exprOff = 4;
            } else if (macro.size() > 3 && macro.substr(0, 3) == "if ") {
                isIf = true;
                exprOff = 3;
            } else if (macro.size() > 7 && macro.substr(0, 7) == "elseif ") {
                isIf = true;
                exprOff = 7;
            }
            if (!isSet && !isIf) continue;

            const std::string_view expr = macro.substr(exprOff);
            // Extract $varName identifiers linearly
            size_t j = 0;
            bool firstVarInSet = true;
            while (j + 1 < expr.size()) {
                if (expr[j] == '$' && (std::isalpha(static_cast<unsigned char>(expr[j + 1])) || expr[j + 1] == '_')) {
                    size_t k = j + 2;
                    while (k < expr.size() && isIdentChar(expr[k])) ++k;
                    const std::string_view vname = expr.substr(j, k - j);
                    const int vid = internVar(vname);
                    const QString qvname = QString::fromUtf8(vname.data(), static_cast<int>(vname.size()));
                    if (isSet && firstVarInSet) {
                        firstVarInSet = false;
                        if (ev.mutations.size() < 24) {
                            ev.mutations.push_back(MutationRef{QStringLiteral("variable"), vid, qvname,
                                                               QStringLiteral("set"), unescapeHtmlSimple(expr.substr(0, std::min<size_t>(expr.size(), 96)))});
                        }
                        addVariableRef(db, vid, ev, QStringLiteral("mutation"),
                                       unescapeHtmlSimple(expr.substr(0, std::min<size_t>(expr.size(), 96))));
                    } else {
                        if (ev.conditions.size() < 24) {
                            ev.conditions.push_back(ConditionRef{QStringLiteral("variable"), vid, qvname,
                                                                 isIf ? QStringLiteral("if") : QStringLiteral("read"),
                                                                 unescapeHtmlSimple(expr.substr(0, std::min<size_t>(expr.size(), 96)))});
                        }
                        addVariableRef(db, vid, ev, QStringLiteral("condition"),
                                       unescapeHtmlSimple(expr.substr(0, std::min<size_t>(expr.size(), 96))));
                    }
                    j = k;
                } else {
                    ++j;
                }
            }
        }

        db.events.push_back(std::move(ev));
    };

    constexpr qint64 kChunkBytes = 2 * 1024 * 1024;
    constexpr size_t kMaxCarryBytes = 4 * 1024 * 1024;
    constexpr std::string_view kOpenNeedle = "<tw-passagedata ";
    constexpr std::string_view kCloseNeedle = "</tw-passagedata>";

    std::string buf;
    buf.reserve(static_cast<size_t>(kChunkBytes) + 65536);
    QByteArray chunk;
    chunk.resize(int(kChunkBytes));
    size_t head = 0;

    while (!f.atEnd()) {
        const qint64 got = f.read(chunk.data(), kChunkBytes);
        if (got <= 0) break;
        buf.append(chunk.constData(), static_cast<size_t>(got));

        while (head < buf.size()) {
            const size_t openPos = buf.find(kOpenNeedle, head);
            if (openPos == std::string::npos) {
                // Keep trailing 32 bytes in case "<tw-passagedata " straddles chunk boundary
                if (buf.size() - head > 32) {
                    head = buf.size() - 32;
                }
                break;
            }
            const size_t gtPos = buf.find('>', openPos + kOpenNeedle.size());
            if (gtPos == std::string::npos) {
                // Partial opening tag at end of chunk
                head = openPos;
                if (buf.size() - head > kMaxCarryBytes) {
                    buf.clear();
                    head = 0;
                }
                break;
            }
            const std::string_view openTag(buf.data() + openPos, gtPos - openPos + 1);
            // Ignore JS string literals containing escaped quotes like pid=\"1\"
            if (openTag.find("pid=\"") == std::string_view::npos) {
                head = gtPos + 1;
                continue;
            }
            const size_t closePos = buf.find(kCloseNeedle, gtPos + 1);
            if (closePos == std::string::npos) {
                head = openPos;
                if (buf.size() - head > kMaxCarryBytes) {
                    buf.clear();
                    head = 0;
                }
                break;
            }
            const std::string_view body(buf.data() + gtPos + 1, closePos - (gtPos + 1));
            scanPassage(openTag, body);
            head = closePos + kCloseNeedle.size();
        }
        if (head >= buf.size()) {
            buf.clear();
            head = 0;
        } else if (head >= 65536 && head * 2 >= buf.size()) {
            const size_t remain = buf.size() - head;
            std::memmove(buf.data(), buf.data() + head, remain);
            buf.resize(remain);
            head = 0;
        }
    }

    db.rebuildIdIndices();
    hints.finalize();
}

// =========================================================================
// Engine 4: TyranoBuilder / TyranoScript (loose .ks + read-only Electron ASAR)
// =========================================================================
void parseTyranoOrElectronAsar(const engine::EngineProfile &profile, GameDatabase &db)
{
    const QDir root(profile.gameDir);
    HintCollector hints(db);
    std::unordered_map<std::string, int> varIdMap;
    varIdMap.reserve(1024);

    // 1. Check loose scenario directories
    QString looseDataDir;
    if (QDir(root.filePath(QStringLiteral("data/scenario"))).exists()) {
        looseDataDir = root.filePath(QStringLiteral("data"));
    } else if (QDir(root.filePath(QStringLiteral("resources/app/data/scenario"))).exists()) {
        looseDataDir = root.filePath(QStringLiteral("resources/app/data"));
    }

    if (!looseDataDir.isEmpty()) {
        QDirIterator it(looseDataDir, {QStringLiteral("*.ks")}, QDir::Files, QDirIterator::Subdirectories);
        const QDir baseDir(looseDataDir);
        while (it.hasNext()) {
            const QString filePath = it.next();
            QFile f(filePath);
            if (!f.open(QIODevice::ReadOnly)) continue;
            const QByteArray bytes = f.read(16 * 1024 * 1024);
            scanTyranoScript(baseDir.relativeFilePath(filePath), bytes, db, hints, varIdMap);
        }
        db.rebuildIdIndices();
        hints.finalize();
        return;
    }

    // 2. Read-only Electron resources/app.asar header + selective .ks extraction
    const QString asarPath = root.filePath(QStringLiteral("resources/app.asar"));
    if (!QFileInfo::exists(asarPath)) {
        return;
    }
    QFile f(asarPath);
    if (!f.open(QIODevice::ReadOnly)) {
        db.warnings.push_back(QStringLiteral("Failed to open Electron ASAR archive: %1").arg(asarPath));
        return;
    }
    const qint64 signedSize = f.size();
    if (signedSize < 16) {
        db.warnings.push_back(QStringLiteral("Electron ASAR archive too small"));
        return;
    }
    const uint64_t fileSize = static_cast<uint64_t>(signedSize);

    uint8_t hdr[16] = {};
    if (f.read(reinterpret_cast<char *>(hdr), 16) != 16) {
        db.warnings.push_back(QStringLiteral("Failed to read Electron ASAR header"));
        return;
    }
    auto u32 = [&](int off) -> uint32_t {
        return uint32_t(hdr[off]) | (uint32_t(hdr[off + 1]) << 8)
             | (uint32_t(hdr[off + 2]) << 16) | (uint32_t(hdr[off + 3]) << 24);
    };
    const uint32_t sizeField = u32(0);
    const uint32_t headerPickleSize = u32(4);
    const uint32_t innerPickleSize = u32(8);
    const uint32_t jsonLen = u32(12);
    const uint64_t baseOffset = 8ULL + uint64_t(headerPickleSize);

    if (sizeField != 4u || headerPickleSize < innerPickleSize || innerPickleSize < jsonLen
        || jsonLen == 0 || jsonLen > 64u * 1024u * 1024u || baseOffset > fileSize || 16ULL + jsonLen > fileSize) {
        db.warnings.push_back(QStringLiteral("Invalid or corrupt Electron ASAR header bounds"));
        return;
    }

    const QByteArray jsonBytes = f.read(jsonLen);
    if (static_cast<uint32_t>(jsonBytes.size()) != jsonLen) {
        db.warnings.push_back(QStringLiteral("Truncated Electron ASAR JSON header"));
        return;
    }
    const Json asarHeader = Json::parse(jsonBytes.constData(), jsonBytes.constData() + jsonBytes.size(), nullptr, false);
    if (asarHeader.is_discarded() || !asarHeader.is_object()) {
        db.warnings.push_back(QStringLiteral("Malformed Electron ASAR JSON header"));
        return;
    }

    QVector<AsarEntry> ksEntries;
    collectAsarKsEntries(asarHeader, {}, baseOffset, fileSize, ksEntries);
    const auto *desc = agt::detect::findEngineDescriptor(db.engineKind);
    if (!ksEntries.isEmpty() && desc && QLatin1String(desc->gameDataKey) == QLatin1String("electron-asar")) {
        db.engineLabel = QStringLiteral("TyranoBuilder (ASAR)");
    }
    for (const auto &entry : ksEntries) {
        if (!f.seek(static_cast<qint64>(entry.offset))) continue;
        const QByteArray bytes = f.read(static_cast<qint64>(entry.size));
        if (static_cast<uint64_t>(bytes.size()) != entry.size) continue;
        scanTyranoScript(entry.path, bytes, db, hints, varIdMap);
    }

    db.rebuildIdIndices();
    hints.finalize();
}

} // namespace detail
} // namespace gamedata
