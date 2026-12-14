#pragma once

#include "offline_workshop/IOfflineTextCodec.h"

#include <QVector>

namespace workshop {

class OfflineCodecRegistry {
public:
    static const IOfflineTextCodec *findCodec(const engine::EngineProfile &profile);
    static const IOfflineTextCodec *findById(const QString &codecId);
    static const QVector<const IOfflineTextCodec *> &allCodecs();
};

} // namespace workshop
