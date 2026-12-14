#include "gamedata/GameDataIndex.h"
#include "detail/GameDataIndexInternal.h"
#include "detect/EngineDescriptor.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QMetaObject>
#include <QtConcurrent/QtConcurrent>

#include <algorithm>
#include <array>
#include <limits>
#include <queue>
#include <unordered_map>
#include <vector>

namespace gamedata {
namespace {

struct DemosaicMatch {
    bool matched = false;
    double confidence = 0.0;
    QString keyword;
};

inline char16_t foldUtf16Char(QChar c) noexcept
{
    const char16_t u = c.unicode();
    if (u < 128) {
        return (u >= u'A' && u <= u'Z') ? static_cast<char16_t>(u + 32) : u;
    }
    return c.toLower().unicode();
}

struct DemosaicAcMatcher {
    static constexpr int kNoMatch = std::numeric_limits<int>::max();

    struct MatchSpec {
        QString keyword;
        double confidence = 0.0;
    };

    struct Node {
        static constexpr size_t kSmallCap = 6;
        std::array<std::pair<char16_t, int>, kSmallCap> smallEdges{};
        uint8_t smallCount = 0;
        std::unordered_map<char16_t, int> largeEdges;
        int fail = 0;
        bool anyNoise = false;
        bool anyStrong = false;
        int bestMatchPriority = kNoMatch;
    };

    std::array<int, 128> rootAscii{};
    std::unordered_map<char16_t, int> rootNonAscii;
    std::vector<Node> nodes;
    std::vector<MatchSpec> matchSpecs;

    int getChild(int state, char16_t ch) const
    {
        if (state == 0) {
            if (ch < 128) return rootAscii[ch];
            const auto it = rootNonAscii.find(ch);
            return it != rootNonAscii.end() ? it->second : 0;
        }
        const Node &n = nodes[static_cast<size_t>(state)];
        for (uint8_t i = 0; i < n.smallCount; ++i) {
            if (n.smallEdges[i].first == ch) return n.smallEdges[i].second;
        }
        if (!n.largeEdges.empty()) {
            const auto it = n.largeEdges.find(ch);
            if (it != n.largeEdges.end()) return it->second;
        }
        return 0;
    }

    int addEdge(int state, char16_t ch)
    {
        if (const int existing = getChild(state, ch); existing != 0) {
            return existing;
        }
        const int id = static_cast<int>(nodes.size());
        nodes.emplace_back();
        if (state == 0) {
            if (ch < 128) rootAscii[ch] = id;
            else rootNonAscii.emplace(ch, id);
            return id;
        }
        Node &n = nodes[static_cast<size_t>(state)];
        if (n.smallCount < Node::kSmallCap) {
            n.smallEdges[n.smallCount++] = {ch, id};
        } else {
            n.largeEdges.emplace(ch, id);
        }
        return id;
    }

    int insertPattern(const QString &pattern)
    {
        int cur = 0;
        const QChar *chars = pattern.constData();
        for (qsizetype i = 0; i < pattern.size(); ++i) {
            cur = addEdge(cur, foldUtf16Char(chars[i]));
        }
        return cur;
    }

    DemosaicAcMatcher() : nodes(1)
    {
        static const QString kStrong[] = {
            QStringLiteral("mosaic"), QStringLiteral("mozaic"), QStringLiteral("censor"),
            QStringLiteral("uncensor"), QStringLiteral("decensor"), QStringLiteral("demosaic"),
            QStringLiteral("モザイク"), QStringLiteral("無修正"), QStringLiteral("无修正"),
            QStringLiteral("马赛克"), QStringLiteral("馬賽克"),
            QStringLiteral("去码"), QStringLiteral("去马"), QStringLiteral("无码"),
        };
        for (const auto &s : kStrong) {
            nodes[static_cast<size_t>(insertPattern(s))].anyStrong = true;
        }

        static const QString kUiBlurNoise[] = {
            QStringLiteral("背景ぼかし"), QStringLiteral("shop背景"),
            QStringLiteral("dialogue_blur"), QStringLiteral("dialog_blur"),
            QStringLiteral("bg_blur"), QStringLiteral("background_blur"),
            QStringLiteral("ui_blur"), QStringLiteral("menu_blur"),
            QStringLiteral("screen_blur"), QStringLiteral("fade_blur"),
            QStringLiteral("motion_blur"),
        };
        for (const auto &s : kUiBlurNoise) {
            nodes[static_cast<size_t>(insertPattern(s))].anyNoise = true;
        }

        const std::pair<QString, double> kOrderedPatterns[] = {
            {QStringLiteral("uncensor"),       0.95},
            {QStringLiteral("decensor"),       0.95},
            {QStringLiteral("demosaic"),       0.95},
            {QStringLiteral("mosaicfilter"),   0.95},
            {QStringLiteral("pixelatefilter"), 0.95},
            {QStringLiteral("clearmosaic"),    0.95},
            {QStringLiteral("censored_blur"),  0.95},
            {QStringLiteral("censor_blur"),    0.95},
            {QStringLiteral("mosaic"),         0.92},
            {QStringLiteral("mozaic"),         0.92},
            {QStringLiteral("censor"),         0.90},
            {QStringLiteral("pixelate"),       0.85},
            {QStringLiteral("blurfilter"),     0.85},
            {QStringLiteral("xray"),           0.78},
            {QStringLiteral("x-ray"),          0.78},
            {QStringLiteral("局部モザイク"),   0.95},
            {QStringLiteral("モザイク"),       0.95},
            {QStringLiteral("無修正"),         0.95},
            {QStringLiteral("无修正"),         0.95},
            {QStringLiteral("去码"),           0.95},
            {QStringLiteral("去马"),           0.95},
            {QStringLiteral("马赛克"),         0.93},
            {QStringLiteral("馬賽克"),         0.93},
            {QStringLiteral("无码"),           0.93},
            {QStringLiteral("局部修正"),       0.92},
            {QStringLiteral("反和谐"),         0.92},
            {QStringLiteral("局部ぼかし"),     0.90},
            {QStringLiteral("黒海苔"),         0.88},
            {QStringLiteral("白消し"),         0.86},
            {QStringLiteral("圣光"),           0.86},
            {QStringLiteral("聖光"),           0.86},
            {QStringLiteral("ぼかし"),         0.85},
        };
        matchSpecs.reserve(std::size(kOrderedPatterns));
        for (const auto &p : kOrderedPatterns) {
            const int pri = static_cast<int>(matchSpecs.size());
            matchSpecs.push_back(MatchSpec{p.first, p.second});
            Node &node = nodes[static_cast<size_t>(insertPattern(p.first))];
            if (pri < node.bestMatchPriority) node.bestMatchPriority = pri;
        }

        // Build Aho-Corasick failure links and propagate suffix outputs in BFS order
        std::queue<int> q;
        for (int child : rootAscii) {
            if (child != 0) {
                nodes[static_cast<size_t>(child)].fail = 0;
                q.push(child);
            }
        }
        for (const auto &kv : rootNonAscii) {
            nodes[static_cast<size_t>(kv.second)].fail = 0;
            q.push(kv.second);
        }

        auto linkChild = [&](int u, char16_t ch, int v) {
            int f = nodes[static_cast<size_t>(u)].fail;
            int nxt = 0;
            while (f != 0 && (nxt = getChild(f, ch)) == 0) {
                f = nodes[static_cast<size_t>(f)].fail;
            }
            if (nxt == 0) nxt = getChild(0, ch);
            Node &vn = nodes[static_cast<size_t>(v)];
            const Node &fn = nodes[static_cast<size_t>(nxt)];
            vn.fail = nxt;
            vn.anyNoise = vn.anyNoise || fn.anyNoise;
            vn.anyStrong = vn.anyStrong || fn.anyStrong;
            if (fn.bestMatchPriority < vn.bestMatchPriority) {
                vn.bestMatchPriority = fn.bestMatchPriority;
            }
            q.push(v);
        };

        while (!q.empty()) {
            const int u = q.front();
            q.pop();
            const uint8_t sc = nodes[static_cast<size_t>(u)].smallCount;
            for (uint8_t i = 0; i < sc; ++i) {
                const auto edge = nodes[static_cast<size_t>(u)].smallEdges[i];
                linkChild(u, edge.first, edge.second);
            }
            for (const auto &kv : nodes[static_cast<size_t>(u)].largeEdges) {
                linkChild(u, kv.first, kv.second);
            }
        }
    }

    DemosaicMatch match(const QString &text, uint64_t *charStepsOut) const
    {
        if (charStepsOut) *charStepsOut = 0;
        if (text.isEmpty()) return {};
        const QChar *chars = text.constData();
        const qsizetype len = text.size();

        int state = 0;
        bool foundNoise = false;
        bool foundStrong = false;
        int bestPri = kNoMatch;
        uint64_t steps = 0;

        for (qsizetype i = 0; i < len; ++i) {
            const char16_t ch = foldUtf16Char(chars[i]);
            bool moved = false;
            while (state != 0) {
                ++steps;
                const int nxt = getChild(state, ch);
                if (nxt != 0) {
                    state = nxt;
                    moved = true;
                    break;
                }
                state = nodes[static_cast<size_t>(state)].fail;
            }
            if (!moved) {
                ++steps;
                state = getChild(0, ch);
            }
            if (state != 0) {
                const Node &n = nodes[static_cast<size_t>(state)];
                if (n.anyNoise) foundNoise = true;
                if (n.anyStrong) foundStrong = true;
                if (n.bestMatchPriority < bestPri) bestPri = n.bestMatchPriority;
            }
        }

        if (charStepsOut) *charStepsOut = steps;
        if (foundNoise && !foundStrong) return {};
        if (bestPri < static_cast<int>(matchSpecs.size())) {
            const MatchSpec &spec = matchSpecs[static_cast<size_t>(bestPri)];
            return {true, spec.confidence, spec.keyword};
        }
        return {};
    }
};

DemosaicMatch matchDemosaicKeyword(const QString &text, uint64_t *charStepsOut = nullptr)
{
    static const DemosaicAcMatcher kMatcher;
    return kMatcher.match(text, charStepsOut);
}

} // namespace

namespace detail {

void HintCollector::consider(const QString &kind,
                             const QString &target,
                             const QString &name,
                             const QString &textToMatch,
                             const QString &evidence)
{
    const DemosaicMatch m = matchDemosaicKeyword(textToMatch);
    if (!m.matched) return;
    const QString dedupKey = kind + QLatin1Char('|') + target;
    if (m_seen.contains(dedupKey)) return;

    constexpr int kSoftCap = 300;
    constexpr int kHardCap = 2000;
    if (m_db.demosaicHints.size() >= kHardCap) return;
    // Once past soft cap, still accept high-confidence hints so they are never shadowed by low-confidence ones
    if (m_db.demosaicHints.size() >= kSoftCap && m.confidence < 0.85) return;

    m_seen.insert(dedupKey);
    DemosaicHint h;
    h.kind = kind;
    h.target = target;
    h.name = name;
    h.evidence = evidence.isEmpty() ? (QStringLiteral("keyword:") + m.keyword) : evidence;
    h.confidence = m.confidence;
    m_db.demosaicHints.push_back(std::move(h));
}

void HintCollector::finalize()
{
    std::stable_sort(m_db.demosaicHints.begin(), m_db.demosaicHints.end(),
                     [](const DemosaicHint &a, const DemosaicHint &b) {
                         return a.confidence > b.confidence;
                     });
    if (m_db.demosaicHints.size() > 300) {
        m_db.demosaicHints.resize(300);
    }
}

QString lookupEntryName(const QVector<NamedEntry> &vec, const QHash<int, int> &idxById, int id)
{
    const auto it = idxById.constFind(id);
    if (it != idxById.constEnd() && it.value() >= 0 && it.value() < vec.size()) {
        return vec[it.value()].name;
    }
    return {};
}

void addSwitchRef(GameDatabase &db, int switchId, const EventSummary &ev, const QString &role, const QString &detail)
{
    if (switchId <= 0) return;
    auto &refs = db.switchRefs[switchId];
    if (refs.size() >= 128) return;
    refs.push_back(EventRef{ev.id, ev.name, ev.location, role, detail});
}

void addVariableRef(GameDatabase &db, int varId, const EventSummary &ev, const QString &role, const QString &detail)
{
    if (varId <= 0) return;
    auto &refs = db.variableRefs[varId];
    if (refs.size() >= 128) return;
    refs.push_back(EventRef{ev.id, ev.name, ev.location, role, detail});
}

} // namespace detail

void GameDatabase::rebuildIdIndices()
{
    auto build = [](const QVector<NamedEntry> &vec, QHash<int, int> &idx) {
        idx.clear();
        idx.reserve(vec.size());
        for (int i = 0; i < vec.size(); ++i) {
            idx.insert(vec[i].id, i);
        }
    };
    build(switches, switchIndexById);
    build(variables, variableIndexById);
    build(items, itemIndexById);
    build(weapons, weaponIndexById);
    build(armors, armorIndexById);
    build(skills, skillIndexById);
    build(actors, actorIndexById);
    build(enemies, enemyIndexById);
    searchIndex.reset();
}

bool GameDatabase::hasData() const
{
    return !switches.isEmpty() || !variables.isEmpty() || !items.isEmpty()
        || !weapons.isEmpty() || !armors.isEmpty() || !skills.isEmpty()
        || !actors.isEmpty() || !enemies.isEmpty() || !events.isEmpty()
        || !demosaicHints.isEmpty();
}

QString GameDatabase::compactSummaryText(int lang) const
{
    const bool zh = (lang == 1);
    if (!hasData()) {
        if (!warnings.isEmpty()) {
            return zh ? QStringLiteral("预解析提示：%1").arg(warnings.first())
                      : QStringLiteral("Pre-parse notice: %1").arg(warnings.first());
        }
        return {};
    }
    const int itemTotal = items.size() + weapons.size() + armors.size() + skills.size();
    QStringList parts;
    if (!switches.isEmpty()) parts << (zh ? QStringLiteral("%1 开关").arg(switches.size()) : QStringLiteral("%1 switches").arg(switches.size()));
    if (!variables.isEmpty()) parts << (zh ? QStringLiteral("%1 变量").arg(variables.size()) : QStringLiteral("%1 vars").arg(variables.size()));
    if (itemTotal > 0) parts << (zh ? QStringLiteral("%1 道具/技能").arg(itemTotal) : QStringLiteral("%1 items/skills").arg(itemTotal));
    if (!events.isEmpty()) parts << (zh ? QStringLiteral("%1 事件").arg(events.size()) : QStringLiteral("%1 events").arg(events.size()));
    if (!demosaicHints.isEmpty()) parts << (zh ? QStringLiteral("%1 处去码线索").arg(demosaicHints.size()) : QStringLiteral("%1 demosaic hints").arg(demosaicHints.size()));

    return (zh ? QStringLiteral("已预解析：") : QStringLiteral("Indexed: "))
        + parts.join(QStringLiteral(" · "))
        + QStringLiteral(" (%1ms)").arg(parseMs);
}

GameDataIndex::GameDataIndex(QObject *parent)
    : QObject(parent)
{
    qRegisterMetaType<std::shared_ptr<const gamedata::GameDatabase>>();
}

GameDataIndex::~GameDataIndex()
{
    m_isClosing.store(true, std::memory_order_release);
    ++m_generation;
    std::vector<QFuture<void>> futures;
    {
        std::lock_guard<std::mutex> lock(m_futuresMutex);
        futures.swap(m_futures);
    }
    for (auto &f : futures) {
        f.waitForFinished();
    }
}

void GameDataIndex::pruneFinishedFuturesLocked()
{
    m_futures.erase(
        std::remove_if(m_futures.begin(), m_futures.end(),
                       [](const QFuture<void> &f) { return f.isFinished(); }),
        m_futures.end());
}

bool GameDataIndex::isEngineSupported(const engine::EngineProfile &profile)
{
    if (!profile.isValid() || profile.gameDir.isEmpty()) return false;
    const auto *desc = agt::detect::findEngineDescriptor(profile.kind);
    if (!desc || !desc->gameDataKey || desc->gameDataKey[0] == '\0') return false;
    const QLatin1String key(desc->gameDataKey);
    if (key == QLatin1String("twine-sugarcube")) {
        return profile.isSugarCube
            || profile.targetPath.endsWith(QStringLiteral(".html"), Qt::CaseInsensitive)
            || profile.targetPath.endsWith(QStringLiteral(".htm"), Qt::CaseInsensitive);
    }
    if (key == QLatin1String("electron-asar")) {
        return QFileInfo::exists(QDir(profile.gameDir).filePath(QStringLiteral("resources/app.asar")));
    }
    return true;
}

bool GameDataIndex::matchDemosaicKeywordStats(const QString &text,
                                              uint64_t *charStepsOut,
                                              double *confidenceOut,
                                              QString *keywordOut)
{
    const DemosaicMatch m = matchDemosaicKeyword(text, charStepsOut);
    if (confidenceOut) *confidenceOut = m.confidence;
    if (keywordOut) *keywordOut = m.keyword;
    return m.matched;
}

std::shared_ptr<const GameDatabase> GameDataIndex::parseSync(const engine::EngineProfile &profile)
{
    QElapsedTimer timer;
    timer.start();

    auto db = std::make_shared<GameDatabase>();
    db->engineKind = profile.kind;
    db->engineLabel = profile.displayName.isEmpty() ? engine::kindToHintString(profile.kind) : profile.displayName;
    db->gameDir = QDir(profile.gameDir).absolutePath();
    db->targetPath = profile.targetPath;

    using ParseFn = void (*)(const engine::EngineProfile &, GameDatabase &);
    static const QHash<QString, ParseFn> kParsers = {
        {QStringLiteral("rpgmaker-mv-mz"),  &detail::parseRpgMakerMvMz},
        {QStringLiteral("rpgmaker-ruby"),   &detail::parseRpgMakerRuby},
        {QStringLiteral("twine-sugarcube"), &detail::parseTwineSugarCube},
        {QStringLiteral("tyrano"),          &detail::parseTyranoOrElectronAsar},
        {QStringLiteral("electron-asar"),   &detail::parseTyranoOrElectronAsar},
        {QStringLiteral("wolf-rpg"),        &detail::parseWolfRpg},
    };
    if (const auto *desc = agt::detect::findEngineDescriptor(profile.kind);
        desc && desc->gameDataKey && desc->gameDataKey[0] != '\0') {
        if (const ParseFn fn = kParsers.value(QString::fromLatin1(desc->gameDataKey), nullptr)) {
            fn(profile, *db);
        }
    }

    db->rebuildSearchIndex();
    db->parseMs = timer.elapsed();
    return db;
}

void GameDataIndex::buildAsync(const engine::EngineProfile &profile)
{
    if (m_isClosing.load(std::memory_order_acquire)) return;
    const uint64_t gen = ++m_generation;
    if (!isEngineSupported(profile)) {
        m_currentDb.reset();
        return;
    }
    const QString gameDir = QDir(profile.gameDir).absolutePath();
    QFuture<void> fut = QtConcurrent::run([this, profile, gameDir, gen]() {
        if (m_isClosing.load(std::memory_order_acquire) || m_generation.load(std::memory_order_acquire) != gen) {
            return;
        }
        auto db = GameDataIndex::parseSync(profile);
        if (m_isClosing.load(std::memory_order_acquire) || m_generation.load(std::memory_order_acquire) != gen) {
            return;
        }
        QMetaObject::invokeMethod(this, [this, gameDir, db, gen]() {
            if (m_isClosing.load(std::memory_order_acquire) || m_generation.load(std::memory_order_acquire) != gen) {
                return; // stale game selection or destructor in progress
            }
            m_currentDb = db;
            emit indexReady(gameDir, db);
        }, Qt::QueuedConnection);
    });
    std::lock_guard<std::mutex> lock(m_futuresMutex);
    pruneFinishedFuturesLocked();
    m_futures.push_back(std::move(fut));
}

void GameDataIndex::clear()
{
    ++m_generation;
    m_currentDb.reset();
}

std::shared_ptr<const GameDatabase> GameDataIndex::currentDatabase() const
{
    return m_currentDb;
}

} // namespace gamedata
