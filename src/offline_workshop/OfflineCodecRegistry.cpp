// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0

#include "detail/OfflineCodecHelpers.h"

namespace workshop {

const QVector<const IOfflineTextCodec *> &OfflineCodecRegistry::allCodecs()
{
    static const QVector<const IOfflineTextCodec *> kAll = {
        detail::mvMzJsonCodec(),
        detail::rgssMarshalCodec(),
        detail::twineHtmlCodec(),
        detail::tyranoKsCodec(),
        detail::wolfOfflineCodec(),
        detail::pgmmvJsonCodec(),
        detail::unrealLocresCodec(),
        detail::godotPckCodec(),
        detail::gameMakerDataWinCodec(),
        detail::javaXmlCodec(),
        detail::artemisScriptCodec(),
        detail::love2dZipCodec(),
    };
    return kAll;
}

const IOfflineTextCodec *OfflineCodecRegistry::findCodec(const engine::EngineProfile &profile)
{
    if (!profile.isValid()) return nullptr;
    for (const IOfflineTextCodec *codec : allCodecs()) {
        if (codec->canHandle(profile)) return codec;
    }
    return nullptr;
}

const IOfflineTextCodec *OfflineCodecRegistry::findById(const QString &codecId)
{
    for (const IOfflineTextCodec *codec : allCodecs()) {
        if (codec->codecId() == codecId) return codec;
    }
    return nullptr;
}

} // namespace workshop
