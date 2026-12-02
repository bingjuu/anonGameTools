#include "GameDataIndex.h"
#include "GameDataIndexInternal.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QMetaObject>
#include <QtConcurrent/QtConcurrent>

#include <algorithm>

namespace gamedata {
namespace {

struct DemosaicMatch {
    bool matched = false;
    double confidence = 0.0;
    QString keyword;
};

DemosaicMatch matchDemosaicKeyword(const QString &text)
{
    if (text.isEmpty()) return {};
    const QString lower = text.toLower();

    auto hasStrongExplicit = [&lower]() -> bool {
        static constexpr const char *kStrongAscii[] = {
            "mosaic", "mozaic", "censor", "uncensor", "decensor", "demosaic",
        };
        for (const char *s : kStrongAscii) {
            if (lower.contains(QLatin1String(s))) return true;
        }
        static const QString kStrongCjk[] = {
            QStringLiteral("モザイク"),
            QStringLiteral("無修正"),
            QStringLiteral("无修正"),
            QStringLiteral("马赛克"),
            QStringLiteral("馬賽克"),
            QStringLiteral("去码"),
            QStringLiteral("去马"),
            QStringLiteral("无码"),
        };
        for (const auto &s : kStrongCjk) {
            if (lower.contains(s)) return true;
        }
        return false;
    };

    static const QString kUiBlurNoise[] = {
        QStringLiteral("背景ぼかし"),
        QStringLiteral("shop背景"),
        QStringLiteral("dialogue_blur"),
        QStringLiteral("dialog_blur"),
        QStringLiteral("bg_blur"),
        QStringLiteral("background_blur"),
        QStringLiteral("ui_blur"),
        QStringLiteral("menu_blur"),
        QStringLiteral("screen_blur"),
        QStringLiteral("fade_blur"),
        QStringLiteral("motion_blur"),
    };
    for (const auto &noise : kUiBlurNoise) {
        if (lower.contains(noise) && !hasStrongExplicit()) {
            return {};
        }
    }

    struct Pattern {
        const char *needle;
        double confidence;
    };
    static constexpr Pattern kPatterns[] = {
        {"uncensor",       0.95},
        {"decensor",       0.95},
        {"demosaic",       0.95},
        {"mosaicfilter",   0.95},
        {"pixelatefilter", 0.95},
        {"clearmosaic",    0.95},
        {"censored_blur",  0.95},
        {"censor_blur",    0.95},
        {"mosaic",         0.92},
        {"mozaic",         0.92},
        {"censor",         0.90},
        {"pixelate",       0.85},
        {"blurfilter",     0.85},
        {"xray",           0.78},
        {"x-ray",          0.78},
    };
    for (const auto &p : kPatterns) {
        const QLatin1String needle(p.needle);
        if (lower.contains(needle)) {
            return {true, p.confidence, QString::fromLatin1(p.needle)};
        }
    }

    static const QPair<QString, double> kCjkPatterns[] = {
        {QStringLiteral("局部モザイク"), 0.95},
        {QStringLiteral("モザイク"),     0.95},
        {QStringLiteral("無修正"),       0.95},
        {QStringLiteral("无修正"),       0.95},
        {QStringLiteral("去码"),         0.95},
        {QStringLiteral("去马"),         0.95},
        {QStringLiteral("马赛克"),       0.93},
        {QStringLiteral("馬賽克"),       0.93},
        {QStringLiteral("无码"),         0.93},
        {QStringLiteral("局部修正"),     0.92},
        {QStringLiteral("反和谐"),       0.92},
        {QStringLiteral("局部ぼかし"),   0.90},
        {QStringLiteral("黒海苔"),       0.88},
        {QStringLiteral("白消し"),       0.86},
        {QStringLiteral("圣光"),         0.86},
        {QStringLiteral("聖光"),         0.86},
        {QStringLiteral("ぼかし"),       0.85},
    };
    for (const auto &p : kCjkPatterns) {
        if (lower.contains(p.first)) {
            return {true, p.second, p.first};
        }
    }
    return {};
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
    switch (profile.kind) {
    case engine::EngineKind::RpgMakerMz:
    case engine::EngineKind::RpgMakerMv:
    case engine::EngineKind::RpgMakerRuby:
    case engine::EngineKind::Tyrano:
    case engine::EngineKind::WolfRpg:
        return true;
    case engine::EngineKind::HtmlWeb:
        return profile.isSugarCube
            || profile.targetPath.endsWith(QStringLiteral(".html"), Qt::CaseInsensitive)
            || profile.targetPath.endsWith(QStringLiteral(".htm"), Qt::CaseInsensitive);
    case engine::EngineKind::Electron:
        return QFileInfo::exists(QDir(profile.gameDir).filePath(QStringLiteral("resources/app.asar")));
    default:
        return false;
    }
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

    switch (profile.kind) {
    case engine::EngineKind::RpgMakerMz:
    case engine::EngineKind::RpgMakerMv:
        detail::parseRpgMakerMvMz(profile, *db);
        break;
    case engine::EngineKind::RpgMakerRuby:
        detail::parseRpgMakerRuby(profile, *db);
        break;
    case engine::EngineKind::HtmlWeb:
        detail::parseTwineSugarCube(profile, *db);
        break;
    case engine::EngineKind::Tyrano:
    case engine::EngineKind::Electron:
        detail::parseTyranoOrElectronAsar(profile, *db);
        break;
    case engine::EngineKind::WolfRpg:
        detail::parseWolfRpg(profile, *db);
        break;
    default:
        break;
    }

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
