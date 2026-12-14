#pragma once

#include "detect/EngineDetector.h"

#include <QFuture>
#include <QHash>
#include <QJsonObject>
#include <QMetaType>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QVector>
#include <atomic>
#include <memory>
#include <mutex>
#include <vector>

namespace gamedata {

struct NamedEntry {
    int id = 0;
    QString name;
    QString description;
    QString category;
    QJsonObject extra;
};

struct ConditionRef {
    QString kind;   // "switch" | "variable" | "item" | "weapon" | "armor" | "actor" | "gold" | "script" | "expr"
    int id = 0;
    QString name;
    QString op;
    QString value;
};

struct MutationRef {
    QString kind;   // "switch" | "variable" | "gold" | "item" | "weapon" | "armor" | "script"
    int id = 0;
    QString name;
    QString op;
    QString value;
};

struct EventSummary {
    QString id;
    QString name;
    QString location;
    QVector<ConditionRef> conditions;
    QVector<MutationRef> mutations;
    QStringList pictureNames;
    QStringList scriptSnippets;
};

struct EventRef {
    QString eventId;
    QString eventName;
    QString location;
    QString role;   // "condition" | "mutation" | "script" | "picture"
    QString detail;
};

struct DemosaicHint {
    QString kind;   // "switch" | "variable" | "picture" | "script" | "passage" | "label" | "plugin"
    QString target;
    QString name;
    QString evidence;
    double confidence = 0.0;
};

struct SearchIndex;

struct GameDatabase {
    engine::EngineKind engineKind = engine::EngineKind::Unknown;
    QString engineLabel;
    QString gameDir;
    QString targetPath;
    qint64 parseMs = 0;

    QVector<NamedEntry> switches;
    QVector<NamedEntry> variables;
    QVector<NamedEntry> items;
    QVector<NamedEntry> weapons;
    QVector<NamedEntry> armors;
    QVector<NamedEntry> skills;
    QVector<NamedEntry> actors;
    QVector<NamedEntry> enemies;

    QHash<int, int> switchIndexById;
    QHash<int, int> variableIndexById;
    QHash<int, int> itemIndexById;
    QHash<int, int> weaponIndexById;
    QHash<int, int> armorIndexById;
    QHash<int, int> skillIndexById;
    QHash<int, int> actorIndexById;
    QHash<int, int> enemyIndexById;

    QVector<EventSummary> events;
    QHash<int, QVector<EventRef>> switchRefs;
    QHash<int, QVector<EventRef>> variableRefs;
    QVector<DemosaicHint> demosaicHints;
    QStringList warnings;
    std::shared_ptr<const SearchIndex> searchIndex;

    void rebuildIdIndices();
    void rebuildSearchIndex();
    bool hasData() const;
    QString compactSummaryText(int lang = 1) const;
};

class GameDataIndex : public QObject {
    Q_OBJECT
public:
    explicit GameDataIndex(QObject *parent = nullptr);
    ~GameDataIndex() override;

    struct QueryStats {
        uint64_t candidateChecks = 0;
        uint64_t postingSteps = 0;
    };

    static bool isEngineSupported(const engine::EngineProfile &profile);
    static std::shared_ptr<const GameDatabase> parseSync(const engine::EngineProfile &profile);
    static QJsonObject query(const GameDatabase &db,
                             const QString &mode,
                             const QJsonObject &args = {},
                             QueryStats *statsOut = nullptr);
    static bool matchDemosaicKeywordStats(const QString &text,
                                          uint64_t *charStepsOut = nullptr,
                                          double *confidenceOut = nullptr,
                                          QString *keywordOut = nullptr);

    void buildAsync(const engine::EngineProfile &profile);
    void clear();
    std::shared_ptr<const GameDatabase> currentDatabase() const;

signals:
    void indexReady(const QString &gameDir, std::shared_ptr<const gamedata::GameDatabase> db);

private:
    void pruneFinishedFuturesLocked();

    std::atomic<uint64_t> m_generation{0};
    std::atomic<bool> m_isClosing{false};
    std::mutex m_futuresMutex;
    std::vector<QFuture<void>> m_futures;
    std::shared_ptr<const GameDatabase> m_currentDb;
};

} // namespace gamedata

Q_DECLARE_METATYPE(std::shared_ptr<const gamedata::GameDatabase>)
