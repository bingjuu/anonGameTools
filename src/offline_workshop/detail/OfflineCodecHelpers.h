#pragma once
// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "detect/EngineDescriptor.h"
#include "offline_workshop/OfflineCodecs.h"
#include "json.hpp"

#include <QByteArray>
#include <QString>
#include <QStringList>

#include <string>
#include <unordered_set>

namespace workshop::detail {

inline bool matchesOfflineCodec(const engine::EngineProfile &profile, const QString &codecId)
{
    const auto *desc = agt::detect::findEngineDescriptor(profile.kind);
    return desc && desc->offlineCodecKey && QLatin1String(desc->offlineCodecKey) == codecId;
}

using OJson = nlohmann::ordered_json;
using Json = nlohmann::json;

bool hasTranslatableContent(const QString &text);

class EntryCollector {
public:
    explicit EntryCollector(ExtractionResult &out) : m_out(out) {}
    void add(const QString &sourceText,
             const QString &contextKey,
             const QString &category,
             const QString &fileRelPath);

private:
    ExtractionResult &m_out;
    std::unordered_set<std::string> m_seen;
};

bool readAllBytes(const QString &path, QByteArray &out, QString *errOut = nullptr);
bool writeAtomicBytes(const QString &path, const QByteArray &bytes, QString *errOut = nullptr);
QByteArray stripUtf8Bom(const QByteArray &raw, bool *hadBom = nullptr);
QString toQString(const std::string &s);
std::string toStdUtf8(const QString &s);
QStringList splitTranslatedBlock(const QString &translated, int targetLines);

bool looksLikeAssetOrCodeToken(const QString &s);
QString unescapeCQuoted(const QString &inner);
QString escapeCQuoted(const QString &val, QChar quoteChar = QLatin1Char('"'));

void processGodotJsonNode(OJson &node,
                          const QString &prefix,
                          const QString &relPath,
                          EntryCollector *collector,
                          const MToolDictionary *dict,
                          int &replaced,
                          int &skipped,
                          int depth = 0);

const IOfflineTextCodec *mvMzJsonCodec();
const IOfflineTextCodec *rgssMarshalCodec();
const IOfflineTextCodec *twineHtmlCodec();
const IOfflineTextCodec *tyranoKsCodec();
const IOfflineTextCodec *wolfOfflineCodec();
const IOfflineTextCodec *pgmmvJsonCodec();
const IOfflineTextCodec *unrealLocresCodec();
const IOfflineTextCodec *godotPckCodec();
const IOfflineTextCodec *gameMakerDataWinCodec();
const IOfflineTextCodec *javaXmlCodec();
const IOfflineTextCodec *artemisScriptCodec();
const IOfflineTextCodec *love2dZipCodec();

} // namespace workshop::detail
