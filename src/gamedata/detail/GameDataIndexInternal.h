#pragma once

#include "gamedata/GameDataIndex.h"

#include <QSet>
#include <QString>
#include <QVector>

namespace gamedata {
namespace detail {

constexpr qint64 kMaxLooseFileBytes = 128LL * 1024LL * 1024LL;

class HintCollector {
public:
    explicit HintCollector(GameDatabase &db) : m_db(db) {}

    void consider(const QString &kind,
                  const QString &target,
                  const QString &name,
                  const QString &textToMatch,
                  const QString &evidence);
    void finalize();

private:
    GameDatabase &m_db;
    QSet<QString> m_seen;
};

QString lookupEntryName(const QVector<NamedEntry> &vec, const QHash<int, int> &idxById, int id);
void addSwitchRef(GameDatabase &db, int switchId, const EventSummary &ev, const QString &role, const QString &detail);
void addVariableRef(GameDatabase &db, int varId, const EventSummary &ev, const QString &role, const QString &detail);

void decodeRmCommand(GameDatabase &db,
                     HintCollector &hints,
                     EventSummary &ev,
                     QSet<QString> &seenPictures,
                     int code,
                     const QVector<int> &iParams,
                     const QVector<QString> &sParams);
void scanRmDemosaicNames(GameDatabase &db, HintCollector &hints);

void parseRpgMakerMvMz(const engine::EngineProfile &profile, GameDatabase &db);
void parseRpgMakerRuby(const engine::EngineProfile &profile, GameDatabase &db);
void parseTwineSugarCube(const engine::EngineProfile &profile, GameDatabase &db);
void parseTyranoOrElectronAsar(const engine::EngineProfile &profile, GameDatabase &db);
void parseWolfRpg(const engine::EngineProfile &profile, GameDatabase &db);

} // namespace detail
} // namespace gamedata
