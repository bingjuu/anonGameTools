#pragma once

#include "detect/EngineDetector.h"
#include "mtool/MToolTranslationStore.h"

#include <QString>
#include <QStringList>
#include <QVector>
#include <atomic>

namespace workshop {

struct ExtractedTextEntry {
    QString sourceText;     // Raw source text preserving real newlines and engine control codes
    QString contextKey;     // Stable locator key (e.g. "Map003.json:ev12:p0:c401#2")
    QString category;       // "dialogue" | "choice" | "name" | "description" | "ui" | "system"
    QString fileRelPath;    // Relative path under game root
};

struct ExtractionResult {
    QString codecId;
    QVector<ExtractedTextEntry> entries;
    QStringList uniqueTexts; // Order-preserving deduplicated texts
    QStringList warnings;
    bool supportsDirectApply = true;
    QString applyDisabledReason;
    qint64 elapsedMs = 0;
};

struct ApplyReport {
    int filesModified = 0;
    int entriesReplaced = 0;
    int entriesSkipped = 0;
    QStringList warnings;
    QString error;
};

class IOfflineTextCodec {
public:
    virtual ~IOfflineTextCodec() = default;
    virtual QString codecId() const = 0;
    virtual QString displayName(int lang) const = 0;
    virtual bool canHandle(const engine::EngineProfile &profile) const = 0;
    virtual bool extract(const engine::EngineProfile &profile,
                         ExtractionResult &out,
                         const std::atomic<bool> &cancelFlag,
                         QString *errorOut = nullptr) const = 0;
    virtual bool apply(const engine::EngineProfile &profile,
                       const MToolDictionary &dict,
                       ApplyReport &outReport,
                       const std::atomic<bool> &cancelFlag,
                       QString *errorOut = nullptr) const = 0;
};

struct ControlTokenGuard {
    static QStringList extractTokens(const QString &text);
    static bool tokensPreserved(const QString &source, const QString &translated);
};

} // namespace workshop
