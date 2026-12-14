#include "llm/GlossaryStore.h"
#include "llm/GlossarySeeds.h"
#include "foundation/BackupStore.h"
#include "foundation/SafeFs.h"

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QStandardPaths>
#include <QTextStream>
#include <algorithm>
#include <array>
#include <memory>
#include <mutex>
#include <queue>
#include <unordered_map>
#include <utility>
#include <vector>

namespace glossarystore {

QString storeDir()
{
    return QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)
           + "/glossary";
}

QString globalFile()
{
    return storeDir() + "/global.json";
}

QJsonObject load(SeedType)
{
    QFile f(globalFile());
    if (!f.open(QIODevice::ReadOnly)) return {};
    return QJsonDocument::fromJson(f.readAll()).object();
}

int compileToXuat(SeedType seed, const QString &gameDir, QString *err, bool enabled, const QString &dictionaryPath)
{
    // 编译区标记：其上为用户条目，其下为本工具每次重写的编译条目（XUAT 忽略 // 行）
    static const QString kCompiledMarker = "// ---- anonGameTools compiled entries below (regenerated at launch; put your own entries above) ----";
    const auto readText = [](const QString &file) {
        QFile f(file);
        return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readAll()) : QString();
    };
    // 词典文件按 _Substitutions.txt 的行规则解析：去空行/注释，只收含 '=' 的行
    const auto parseLines = [](const QString &text) {
        QStringList lines;
        for (const QString &line : text.split('\n')) {
            const QString trimmed = line.trimmed();
            if (!trimmed.isEmpty() && !trimmed.startsWith("//") && trimmed.contains('='))
                lines << trimmed;
        }
        return lines;
    };

    // 无标记的旧文件兜底：本工具编译过的行 = 三套内置词典 ∪ 全局表 ∪ 导入词典；其余才是用户条目
    QSet<QString> builtIn;
    for (const QStringList &pairs : {glossaryseeds::adult(), glossaryseeds::standard(), glossaryseeds::galgame()})
        for (const QString &pair : pairs) builtIn.insert(pair);
    const QJsonObject global = load();
    const QStringList imported = parseLines(readText(dictionaryPath));
    QSet<QString> compiled = builtIn;
    for (auto it = global.begin(); it != global.end(); ++it)
        compiled.insert(it.key() + "=" + it.value().toString());
    for (const QString &pair : imported) compiled.insert(pair);

    // 开关开：所选内置词典，叠加全局表（跳过旧版落盘的种子行，换种子才生效），再叠加导入词典
    QJsonObject terms;
    if (enabled) {
        const QStringList pairs = seed == SeedType::Adult ? glossaryseeds::adult()
                                : seed == SeedType::Standard ? glossaryseeds::standard()
                                : seed == SeedType::Galgame ? glossaryseeds::galgame()
                                : QStringList();
        for (const QString &pair : pairs)
            terms.insert(pair.section('=', 0, 0), pair.section('=', 1));
        for (auto it = global.begin(); it != global.end(); ++it)
            if (!builtIn.contains(it.key() + "=" + it.value().toString()))
                terms.insert(it.key(), it.value());
        for (const QString &pair : imported)
            terms.insert(pair.section('=', 0, 0), pair.section('=', 1));
    }

    const QString path = gameDir
        + "/BepInEx/plugins/XUnity.AutoTranslator/Translation/_Substitutions.txt";
    if (!agt::backup::backupPaths(gameDir, {path}, err)) return -1; // 改写前备份（首次）
    QDir().mkpath(gameDir + "/BepInEx/plugins/XUnity.AutoTranslator/Translation");

    // 读取用户既有条目（保留，不清空）：有标记取标记以上；无标记按集合剔除上次编译进去的行
    const QString existing = readText(path);
    const int marker = existing.indexOf(kCompiledMarker);
    QStringList userLines;
    for (const QString &line : parseLines(marker >= 0 ? existing.left(marker) : existing))
        if (marker >= 0 || !compiled.contains(line)) userLines << line;

    // 术语 → 条目（跳过用户词典已有的原文，不重复）
    QStringList out;
    QSet<QString> seenSources;
    for (const QString &l : userLines) {
        out << l;
        seenSources.insert(l.section('=', 0, 0));
    }
    out << kCompiledMarker;
    int added = 0;
    for (auto it = terms.begin(); it != terms.end(); ++it) {
        if (seenSources.contains(it.key())) continue;
        out << it.key() + "=" + it.value().toString();
        ++added;
    }

    const QByteArray payload = ("// anonGameTools glossary (auto-compiled; user entries preserved)\n"
                                + out.join('\n')).toUtf8();
    if (!agt::fs::writeAtomic(path, payload, err)) {
        return -1;
    }
    return added;
}

namespace {

inline char16_t foldUtf16Char(QChar c) noexcept
{
    const char16_t u = c.unicode();
    if (u < 128) {
        return (u >= u'A' && u <= u'Z') ? static_cast<char16_t>(u + 32) : u;
    }
    return c.toLower().unicode();
}

struct TermEntry {
    QString source;
    QString target;
};

struct AcNode {
    static constexpr size_t kSmallCap = 8;
    std::array<std::pair<char16_t, int>, kSmallCap> smallEdges{};
    uint8_t smallCount = 0;
    std::unordered_map<char16_t, int> largeEdges;
    int fail = 0;
    int dictLink = -1;
    int termId = -1;
};

struct AhoCorasickAutomaton {
    std::vector<TermEntry> terms;
    std::vector<int> rootTable; // 65536-entry O(1) UTF-16 root transition table
    std::vector<AcNode> nodes;

    AhoCorasickAutomaton() : rootTable(65536, 0), nodes(1) {}

    int getChild(int state, char16_t ch) const
    {
        if (state == 0)
            return rootTable[ch];
        const AcNode &n = nodes[state];
        for (uint8_t i = 0; i < n.smallCount; ++i) {
            if (n.smallEdges[i].first == ch)
                return n.smallEdges[i].second;
        }
        if (!n.largeEdges.empty()) {
            const auto it = n.largeEdges.find(ch);
            if (it != n.largeEdges.end())
                return it->second;
        }
        return 0;
    }

    int addEdge(int state, char16_t ch)
    {
        if (state == 0) {
            if (rootTable[ch] != 0)
                return rootTable[ch];
            const int id = static_cast<int>(nodes.size());
            nodes.emplace_back();
            rootTable[ch] = id;
            return id;
        }
        if (const int existing = getChild(state, ch); existing != 0)
            return existing;
        const int id = static_cast<int>(nodes.size());
        nodes.emplace_back();
        AcNode &n = nodes[state];
        if (n.smallCount < AcNode::kSmallCap) {
            n.smallEdges[n.smallCount++] = {ch, id};
        } else {
            n.largeEdges.emplace(ch, id);
        }
        return id;
    }
};

std::shared_ptr<const AhoCorasickAutomaton> buildAutomatonLocked(
    const QMap<QString, QString> &imported,
    const QMap<QString, QString> &builtin)
{
    auto ac = std::make_shared<AhoCorasickAutomaton>();
    QSet<QString> seenLower;

    auto insertLayer = [&](const QMap<QString, QString> &layer) {
        for (auto it = layer.cbegin(); it != layer.cend(); ++it) {
            const QString &srcKey = it.key();
            if (srcKey.isEmpty())
                continue;
            QString folded(srcKey.size(), Qt::Uninitialized);
            const QChar *srcChars = srcKey.constData();
            QChar *dstChars = folded.data();
            for (qsizetype i = 0; i < srcKey.size(); ++i) {
                dstChars[i] = QChar(foldUtf16Char(srcChars[i]));
            }
            if (seenLower.contains(folded))
                continue;
            seenLower.insert(folded);
            const int tid = static_cast<int>(ac->terms.size());
            ac->terms.push_back(TermEntry{srcKey, it.value()});
            int cur = 0;
            const QChar *chars = folded.constData();
            const qsizetype len = folded.size();
            for (qsizetype i = 0; i < len; ++i) {
                cur = ac->addEdge(cur, chars[i].unicode());
            }
            ac->nodes[cur].termId = tid;
        }
    };

    // Imported glossary entries take precedence over built-in seed entries.
    insertLayer(imported);
    insertLayer(builtin);

    std::queue<int> q;
    for (uint32_t c = 0; c < 65536; ++c) {
        const int child = ac->rootTable[c];
        if (child != 0) {
            ac->nodes[child].fail = 0;
            ac->nodes[child].dictLink = -1;
            q.push(child);
        }
    }

    auto processChild = [&](int u, char16_t ch, int v) {
        int f = ac->nodes[u].fail;
        int nxt = 0;
        while (f != 0 && (nxt = ac->getChild(f, ch)) == 0) {
            f = ac->nodes[f].fail;
        }
        if (nxt == 0)
            nxt = ac->rootTable[ch];
        ac->nodes[v].fail = nxt;
        ac->nodes[v].dictLink = (ac->nodes[nxt].termId >= 0) ? nxt : ac->nodes[nxt].dictLink;
        q.push(v);
    };

    while (!q.empty()) {
        const int u = q.front();
        q.pop();
        const uint8_t smallCount = ac->nodes[u].smallCount;
        for (uint8_t i = 0; i < smallCount; ++i) {
            const auto edge = ac->nodes[u].smallEdges[i];
            processChild(u, edge.first, edge.second);
        }
        if (!ac->nodes[u].largeEdges.empty()) {
            // Snapshot largeEdges keys/values since nodes vector may not reallocate during BFS,
            // and processChild only mutates child fail/dictLink.
            for (const auto &kv : ac->nodes[u].largeEdges) {
                processChild(u, kv.first, kv.second);
            }
        }
    }

    return ac;
}

struct PromptTermTable {
    std::mutex guard;
    std::shared_ptr<const AhoCorasickAutomaton> automaton;
};

PromptTermTable &promptTable()
{
    static PromptTermTable table;
    return table;
}
} // namespace

void setPromptTerms(const QString &importedFile, const QMap<QString, QString> &builtin)
{
    // 导入文件：每行第一个 '=' 分隔原文与译文，两侧去空白后均非空才收录，后出现的同名行覆盖前者
    QMap<QString, QString> imported;
    QFile file(importedFile);
    if (!importedFile.isEmpty() && file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        QTextStream lines(&file);
        lines.setEncoding(QStringConverter::Utf8);
        QString line;
        while (lines.readLineInto(&line)) {
            const int split = line.indexOf('=');
            if (split <= 0) continue;
            const QString source = line.left(split).trimmed(), target = line.mid(split + 1).trimmed();
            if (!source.isEmpty() && !target.isEmpty()) imported.insert(source, target);
        }
    }
    auto nextAutomaton = buildAutomatonLocked(imported, builtin);
    auto &table = promptTable();
    std::lock_guard<std::mutex> hold(table.guard);
    table.automaton = std::move(nextAutomaton);
}

QString promptTermsForWithStats(const QString &text,
                                uint64_t *transitionsOut,
                                uint64_t *seenInitOpsOut)
{
    if (transitionsOut) *transitionsOut = 0;
    if (seenInitOpsOut) *seenInitOpsOut = 0;
    if (text.isEmpty())
        return {};

    std::shared_ptr<const AhoCorasickAutomaton> snap;
    {
        auto &table = promptTable();
        std::lock_guard<std::mutex> hold(table.guard);
        snap = table.automaton;
    }
    if (!snap || snap->terms.empty())
        return {};

    const QChar *chars = text.constData();
    const qsizetype len = text.size();

    // Small-hit inline dedup (<= 16 hits: ZERO O(T) alloc/init even on a cold thread)
    // spilling seamlessly into a thread_local generation-stamped seen table (O(1) per call).
    struct SeenGen {
        std::vector<uint32_t> stamps;
        uint32_t gen = 0;
    };
    thread_local SeenGen tlSeen;
    constexpr size_t kSmallMatchCap = 16;
    bool usingGenTable = false;
    uint32_t curGen = 0;
    uint64_t seenInitOps = 0;

    std::vector<int> matchedIds;
    matchedIds.reserve(kSmallMatchCap);

    auto markSeenIfNew = [&](int tid) -> bool {
        if (!usingGenTable) {
            for (int existing : matchedIds) {
                if (existing == tid) return false;
            }
            if (matchedIds.size() < kSmallMatchCap) {
                matchedIds.push_back(tid);
                return true;
            }
            const size_t termCount = snap->terms.size();
            if (tlSeen.stamps.size() < termCount) {
                seenInitOps += static_cast<uint64_t>(termCount - tlSeen.stamps.size());
                tlSeen.stamps.resize(termCount, 0u);
            }
            ++tlSeen.gen;
            if (tlSeen.gen == 0u) {
                seenInitOps += static_cast<uint64_t>(tlSeen.stamps.size());
                std::fill(tlSeen.stamps.begin(), tlSeen.stamps.end(), 0u);
                tlSeen.gen = 1u;
            }
            curGen = tlSeen.gen;
            for (int existing : matchedIds) {
                tlSeen.stamps[static_cast<size_t>(existing)] = curGen;
            }
            usingGenTable = true;
        }
        uint32_t &stamp = tlSeen.stamps[static_cast<size_t>(tid)];
        if (stamp == curGen) return false;
        stamp = curGen;
        matchedIds.push_back(tid);
        return true;
    };

    int state = 0;
    uint64_t transitions = 0;

    for (qsizetype i = 0; i < len; ++i) {
        const char16_t ch = foldUtf16Char(chars[i]);
        bool matched = false;
        while (state != 0) {
            ++transitions;
            const int nxt = snap->getChild(state, ch);
            if (nxt != 0) {
                state = nxt;
                matched = true;
                break;
            }
            state = snap->nodes[state].fail;
        }
        if (!matched) {
            ++transitions;
            state = snap->rootTable[ch];
        }
        if (state != 0) {
            const AcNode &node = snap->nodes[state];
            if (node.termId >= 0) {
                markSeenIfNew(node.termId);
            }
            for (int out = node.dictLink; out >= 0; out = snap->nodes[out].dictLink) {
                const int tid = snap->nodes[out].termId;
                if (tid >= 0 && !markSeenIfNew(tid)) {
                    break;
                }
            }
        }
    }

    if (transitionsOut) *transitionsOut = transitions;
    if (seenInitOpsOut) *seenInitOpsOut = seenInitOps;
    if (matchedIds.empty())
        return {};

    std::sort(matchedIds.begin(), matchedIds.end());
    QString out = QStringLiteral("【术语对照 / Glossary】\n");
    for (int id : matchedIds) {
        out += snap->terms[id].source;
        out += QStringLiteral(" = ");
        out += snap->terms[id].target;
        out += QLatin1Char('\n');
    }
    return out;
}

QString promptTermsFor(const QString &text)
{
    return promptTermsForWithStats(text, nullptr);
}

} // namespace glossarystore
